/**********************************************************************

  struct.c -

  $Author$
  created at: Tue Mar 22 18:44:30 JST 1995

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

#include "id.h"
#include "internal.h"
#include "internal/class.h"
#include "internal/error.h"
#include "internal/hash.h"
#include "internal/object.h"
#include "internal/proc.h"
#include "internal/struct.h"
#include "internal/symbol.h"
#include "vm_core.h"
#include "builtin.h"

/* only for struct[:field] access */
enum {
    AREF_HASH_UNIT = 5,
    AREF_HASH_THRESHOLD = 10
};

/* Note: Data is a stricter version of the Struct: no attr writers & no
   hash-alike/array-alike behavior. It shares most of the implementation
   on the C level, but is unrelated on the Ruby level. */
VALUE rb_cStruct;
static VALUE rb_cData;

// The classes that Struct.new, Data.define and the C API make have one inline
// field, holding a hidden object that wraps this. Their subclasses share it.
struct struct_info {
    VALUE members;      // frozen hidden Array of the member names
    VALUE back_members; // what struct_member_pos() searches
    VALUE keyword_init; // the keyword_init option of Struct.new
};

RUBY_REFERENCES(struct_info_refs) = {
    RUBY_REF_EDGE(struct struct_info, members),
    RUBY_REF_EDGE(struct struct_info, back_members),
    RUBY_REF_EDGE(struct struct_info, keyword_init),
    RUBY_REF_END
};

static const rb_data_type_t struct_info_type = {
    "struct/info",
    {
        RUBY_REFS_LIST_PTR(struct_info_refs),
        RUBY_TYPED_DEFAULT_FREE,
        NULL, // Nothing allocated outside of the object
    },
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_DECL_MARKING | RUBY_TYPED_EMBEDDABLE
};

static VALUE struct_alloc(VALUE);

// NULL when +klass+ is not a Struct / Data class.
static inline const struct struct_info *
struct_info_of(VALUE klass)
{
    if (LIKELY(RCLASS_HAS_STRUCT_INLINE_FIELD(klass))) {
        VALUE info = RCLASS_STRUCT_INLINE_FIELD(klass);
        if (LIKELY(!NIL_P(info))) return RTYPEDDATA_GET_DATA(info);
    }
    else if (RCLASS_SINGLETON_P(klass)) {
        // A singleton class is made without the field.
        return struct_info_of(rb_class_real(klass));
    }
    return NULL;
}

// nil for a class that is not a Struct / Data class.
static inline VALUE
struct_s_members(VALUE klass)
{
    const struct struct_info *info = struct_info_of(klass);
    return info ? info->members : Qnil;
}

VALUE
rb_struct_s_keyword_init(VALUE klass)
{
    const struct struct_info *info = struct_info_of(klass);
    return info ? info->keyword_init : Qnil;
}

VALUE
rb_struct_s_members(VALUE klass)
{
    Check_Type(klass, T_CLASS);
    VALUE members = struct_s_members(klass);

    if (NIL_P(members)) {
        rb_raise(rb_eTypeError, "uninitialized struct");
    }
    return members;
}

VALUE
rb_struct_members(VALUE s)
{
    VALUE members = rb_struct_s_members(rb_obj_class(s));

    if (RSTRUCT_LEN_RAW(s) != RARRAY_LEN(members)) {
        rb_raise(rb_eTypeError, "struct size differs (%"PRIdLEN" required %"PRIdLEN" given)",
                 RARRAY_LEN(members), RSTRUCT_LEN_RAW(s));
    }
    return members;
}

static rb_len_t
struct_member_pos_ideal(VALUE name, rb_len_t mask)
{
    /* (id & (mask/2)) * 2 */
    return (SYM2ID(name) >> (ID_SCOPE_SHIFT - 1)) & mask;
}

static rb_len_t
struct_member_pos_probe(rb_len_t prev, rb_len_t mask)
{
    /* (((prev/2) * AREF_HASH_UNIT + 1) & (mask/2)) * 2 */
    return (prev * AREF_HASH_UNIT + 2) & mask;
}

static VALUE
struct_set_members(VALUE klass, VALUE /* frozen hidden array */ members)
{
    VALUE back;
    const rb_len_t members_length = RARRAY_LEN(members);

    if (members_length <= AREF_HASH_THRESHOLD) {
        back = members;
    }
    else {
        rb_len_t i, j, mask = 64;
        VALUE name;

        while (mask < members_length * AREF_HASH_UNIT) mask *= 2;

        back = rb_ary_hidden_new(mask + 1);
        rb_ary_store(back, mask, INT2FIX(members_length));
        mask -= 2;			  /* mask = (2**k-1)*2 */

        for (i=0; i < members_length; i++) {
            name = RARRAY_AREF(members, i);

            j = struct_member_pos_ideal(name, mask);

            for (;;) {
                if (!RTEST(RARRAY_AREF(back, j))) {
                    rb_ary_store(back, j, name);
                    rb_ary_store(back, j + 1, INT2FIX(i));
                    break;
                }
                j = struct_member_pos_probe(j, mask);
            }
        }
        OBJ_FREEZE(back);
    }
    struct struct_info *info;
    VALUE info_obj = TypedData_Make_Struct(0, struct struct_info, &struct_info_type, info);
    RB_OBJ_WRITE(info_obj, &info->members, members);
    RB_OBJ_WRITE(info_obj, &info->back_members, back);
    info->keyword_init = Qnil;
    /* Subclasses made in other Ractors inherit info_obj by pointer. keyword_init,
     * the only later write, is always nil, true or false. */
    if (!RB_OBJ_SHAREABLE_P(members)) RB_OBJ_SET_SHAREABLE(members);
    if (!RB_OBJ_SHAREABLE_P(back)) RB_OBJ_SET_SHAREABLE(back);
    RB_OBJ_SET_SHAREABLE(info_obj);
    RCLASS_SET_STRUCT_INLINE_FIELD(klass, info_obj);

    return members;
}

static inline int
struct_member_pos(VALUE s, VALUE name)
{
    const struct struct_info *info = struct_info_of(rb_obj_class(s));
    rb_len_t j, mask;

    if (UNLIKELY(!info)) {
        rb_raise(rb_eTypeError, "uninitialized struct");
    }
    VALUE back = info->back_members;

    mask = RARRAY_LEN(back);

    if (mask <= AREF_HASH_THRESHOLD) {
        if (UNLIKELY(RSTRUCT_LEN_RAW(s) != mask)) {
            rb_raise(rb_eTypeError,
                     "struct size differs (%"PRIdLEN" required %"PRIdLEN" given)",
                     mask, RSTRUCT_LEN_RAW(s));
        }
        for (j = 0; j < mask; j++) {
            if (RARRAY_AREF(back, j) == name)
                return (int)j;
        }
        return -1;
    }

    if (UNLIKELY(RSTRUCT_LEN_RAW(s) != FIX2INT(RARRAY_AREF(back, mask-1)))) {
        rb_raise(rb_eTypeError, "struct size differs (%d required %"PRIdLEN" given)",
                 FIX2INT(RARRAY_AREF(back, mask-1)), RSTRUCT_LEN_RAW(s));
    }

    mask -= 3;
    j = struct_member_pos_ideal(name, mask);

    for (;;) {
        VALUE e = RARRAY_AREF(back, j);
        if (e == name)
            return FIX2INT(RARRAY_AREF(back, j + 1));
        if (!RTEST(e)) {
            return -1;
        }
        j = struct_member_pos_probe(j, mask);
    }
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    <created_class>.members -> array_of_symbols
 *
 *  Returns an array of the symbol member names in the created class:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  Point.members # => [:x, :y]
 *  ```
 *
 */

static VALUE
rb_struct_s_members_m(VALUE klass)
{
    VALUE members = rb_struct_s_members(klass);

    return rb_ary_dup(members);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    members -> array_of_symbols
 *
 *  Returns an array of the symbol member names in an instance of the created class:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  point = Point.new(2, 3) # => #<struct Point x=2, y=3>
 *  point.members           # => [:x, :y]
 *  ```
 *
 */

static VALUE
rb_struct_members_m(VALUE obj)
{
    return rb_struct_s_members_m(rb_obj_class(obj));
}

VALUE
rb_struct_getmember(VALUE obj, ID id)
{
    VALUE slot = ID2SYM(id);
    int i = struct_member_pos(obj, slot);
    if (i != -1) {
        return RSTRUCT_GET_RAW(obj, i);
    }
    rb_name_err_raise("'%1$s' is not a struct member", obj, ID2SYM(id));

    UNREACHABLE_RETURN(Qnil);
}

static void
rb_struct_modify(VALUE s)
{
    rb_check_frozen(s);
}

static VALUE
anonymous_struct(VALUE klass)
{
    VALUE nstr = rb_class_new_with_struct_inline_field(klass);
    rb_make_metaclass(nstr, RBASIC(klass)->klass);
    return nstr;
}

NORETURN(static void invalid_struct_pos(VALUE s, VALUE idx));

static void
define_aref_method(VALUE nstr, VALUE name, VALUE off)
{
    rb_add_method_optimized(nstr, SYM2ID(name), OPTIMIZED_METHOD_TYPE_STRUCT_AREF, FIX2UINT(off), METHOD_VISI_PUBLIC);
}

void
rb_struct_define_aref_method(VALUE nstr, ID name, unsigned int off)
{
    rb_add_method_optimized(nstr, name, OPTIMIZED_METHOD_TYPE_STRUCT_AREF, off, METHOD_VISI_PUBLIC);
}

static void
define_aset_method(VALUE nstr, VALUE name, VALUE off)
{
    rb_add_method_optimized(nstr, SYM2ID(name), OPTIMIZED_METHOD_TYPE_STRUCT_ASET, FIX2UINT(off), METHOD_VISI_PUBLIC);
}

static VALUE
rb_struct_s_inspect(VALUE klass)
{
    VALUE inspect = rb_class_name(klass);
    if (RTEST(rb_struct_s_keyword_init(klass))) {
        rb_str_cat_cstr(inspect, "(keyword_init: true)");
    }
    return inspect;
}

static VALUE rb_data_initialize_m(int argc, const VALUE *argv, VALUE self);

// Given every member, Data#initialize can only store them and freeze the
// instance: it raises nothing and calls no Ruby code. So when initialize is
// that method, the members can be stored without calling it.
static bool
data_initialize_default_p(VALUE klass)
{
    const rb_callable_method_entry_t *cme = rb_callable_method_entry(klass, idInitialize);
    return cme && METHOD_ENTRY_CFUNC_EQL_P(cme, rb_data_initialize_m);
}

static VALUE
rb_data_s_new(int argc, const VALUE *argv, VALUE klass)
{
    if (rb_keyword_given_p()) {
        if (argc > 1 || !RB_TYPE_P(argv[0], T_HASH)) {
            rb_error_arity(argc, 0, 0);
        }
        return rb_class_new_instance_pass_kw(argc, argv, klass);
    }
    else {
        VALUE members = struct_s_members(klass);
        int num_members = RARRAY_LENINT(members);

        rb_check_arity(argc, 0, num_members);
        if (argc == num_members && data_initialize_default_p(klass)) {
            VALUE self = rb_obj_alloc(klass);
            for (rb_len_t i=0; i<argc; i++) {
                RSTRUCT_SET_RAW(self, i, argv[i]);
            }
            OBJ_FREEZE(self);
            return self;
        }
        VALUE arg_hash = rb_hash_new_capa(argc);
        for (rb_len_t i=0; i<argc; i++) {
            VALUE k = rb_ary_entry(members, i), v = argv[i];
            rb_hash_aset(arg_hash, k, v);
        }
        return rb_class_new_instance_kw(1, &arg_hash, klass, RB_PASS_KEYWORDS);
    }
}

#if 0 /* for RDoc */

/*
 * :markup: markdown
 *
 * call-seq:
 *   <created_class>.keyword_init? -> nil, true, or false
 *
 * Returns the setting for keyword initialization in the created class.
 * See section "Keyword and Positional Arguments" in ::new.
 *
 * The returned value is:
 *
 * - `nil` if the setting was given as `nil` (the default).
 * - `false` if the setting was given as `false`.
 * - `true` otherwise.
 *
 * Examples:
 *
 * ```
 * Struct.new(:x).keyword_init?                      # => nil
 * Struct.new(:x, keyword_init: true).keyword_init?  # => true
 * Struct.new(:x, keyword_init: false).keyword_init? # => false
 * Struct.new(:x, keyword_init: 1).keyword_init?     # => true
 * ```
 *
 */
static VALUE
rb_struct_s_keyword_init_p(VALUE obj)
{
}
#endif

#define rb_struct_s_keyword_init_p rb_struct_s_keyword_init

static VALUE
setup_struct(VALUE nstr, VALUE members)
{
    rb_len_t i, len;

    members = struct_set_members(nstr, members);

    rb_define_alloc_func(nstr, struct_alloc);
    rb_define_singleton_method(nstr, "new", rb_class_new_instance_pass_kw, -1);
    rb_define_singleton_method(nstr, "[]", rb_class_new_instance_pass_kw, -1);
    rb_define_singleton_method(nstr, "members", rb_struct_s_members_m, 0);
    rb_define_singleton_method(nstr, "inspect", rb_struct_s_inspect, 0);
    rb_define_singleton_method(nstr, "keyword_init?", rb_struct_s_keyword_init_p, 0);

    len = RARRAY_LEN(members);
    for (i=0; i< len; i++) {
        VALUE sym = RARRAY_AREF(members, i);
        ID id = SYM2ID(sym);
        VALUE off = LEN2NUM(i);

        define_aref_method(nstr, sym, off);
        define_aset_method(nstr, ID2SYM(rb_id_attrset(id)), off);
    }

    return nstr;
}

static VALUE
setup_data(VALUE subclass, VALUE members)
{
    rb_len_t i, len;

    members = struct_set_members(subclass, members);

    rb_define_alloc_func(subclass, struct_alloc);
    VALUE sclass = rb_singleton_class(subclass);
    rb_undef_method(sclass, "define");
    rb_define_method(sclass, "new", rb_data_s_new, -1);
    rb_define_method(sclass, "[]", rb_data_s_new, -1);
    rb_define_method(sclass, "members", rb_struct_s_members_m, 0);
    rb_define_method(sclass, "inspect", rb_struct_s_inspect, 0); // FIXME: just a separate method?..

    len = RARRAY_LEN(members);
    for (i=0; i< len; i++) {
        VALUE sym = RARRAY_AREF(members, i);
        VALUE off = LEN2NUM(i);

        define_aref_method(subclass, sym, off);
    }

    return subclass;
}

VALUE
rb_struct_alloc_noinit(VALUE klass)
{
    return struct_alloc(klass);
}

static VALUE
struct_make_members_list(va_list ar)
{
    char *mem;
    VALUE ary, list = rb_ident_hash_new();
    RBASIC_CLEAR_CLASS(list);
    while ((mem = va_arg(ar, char*)) != 0) {
        VALUE sym = rb_sym_intern_ascii_cstr(mem);
        if (RTEST(rb_hash_has_key(list, sym))) {
            rb_raise(rb_eArgError, "duplicate member: %s", mem);
        }
        rb_hash_aset(list, sym, Qtrue);
    }
    ary = rb_hash_keys(list);
    RBASIC_CLEAR_CLASS(ary);
    OBJ_FREEZE(ary);
    return ary;
}

static void
struct_register_under(VALUE outer, VALUE name, VALUE klass)
{
    if (!outer) outer = rb_cObject;

    name = rb_str_to_str(name);

    if (!rb_is_const_name(name)) {
        rb_name_err_raise("identifier %1$s needs to be constant",
                          outer, name);
    }

    ID id = rb_to_id(name);
    if (rb_const_defined_at(outer, id)) {
        rb_warn("redefining constant %"PRIsVALUE"::%"PRIsVALUE, outer, name);
        rb_mod_remove_const(outer, ID2SYM(id));
    }

    rb_set_class_path_string(klass, outer, name);
    rb_const_set(outer, id, klass);
}

static VALUE
struct_define_without_accessor(VALUE outer, const char *class_name, VALUE super, rb_alloc_func_t alloc, VALUE members)
{
    VALUE klass = anonymous_struct(super);
    struct_set_members(klass, members);

    if (alloc) {
        rb_define_alloc_func(klass, alloc);
    }
    else {
        rb_define_alloc_func(klass, struct_alloc);
    }

    if (class_name) {
        VALUE name = rb_enc_interned_str_cstr(class_name, rb_usascii_encoding());
        struct_register_under(outer, name, klass);
        rb_vm_register_global_object(klass);
    }

    rb_class_inherited(super, klass);

    return klass;
}

VALUE
rb_struct_define_without_accessor_under(VALUE outer, const char *class_name, VALUE super, rb_alloc_func_t alloc, ...)
{
    va_list ar;
    VALUE members;

    va_start(ar, alloc);
    members = struct_make_members_list(ar);
    va_end(ar);

    return struct_define_without_accessor(outer, class_name, super, alloc, members);
}

VALUE
rb_struct_define_without_accessor(const char *class_name, VALUE super, rb_alloc_func_t alloc, ...)
{
    va_list ar;
    VALUE members;

    va_start(ar, alloc);
    members = struct_make_members_list(ar);
    va_end(ar);

    return struct_define_without_accessor(0, class_name, super, alloc, members);
}

VALUE
rb_struct_define(const char *class_name, ...)
{
    va_list ar;

    va_start(ar, class_name);
    VALUE ary = struct_make_members_list(ar);
    va_end(ar);

    VALUE klass = anonymous_struct(rb_cStruct);
    setup_struct(klass, ary);

    if (class_name) {
        VALUE name = rb_enc_interned_str_cstr(class_name, rb_usascii_encoding());
        struct_register_under(rb_cStruct, name, klass);
        rb_vm_register_global_object(klass);
    }

    rb_class_inherited(rb_cStruct, klass);

    return klass;
}

VALUE
rb_struct_define_under(VALUE outer, const char *class_name, ...)
{
    va_list ar;
    VALUE ary;

    va_start(ar, class_name);
    ary = struct_make_members_list(ar);
    va_end(ar);

    VALUE klass = anonymous_struct(rb_cStruct);
    setup_struct(klass, ary);

    VALUE name = rb_enc_interned_str_cstr(class_name, rb_usascii_encoding());
    struct_register_under(outer, name, klass);
    rb_vm_register_global_object(klass);

    rb_class_inherited(rb_cStruct, klass);

    return klass;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    Struct::new(class_name, *members, keyword_init: nil) -> named_class
 *    Struct::new(class_name, *members, keyword_init: nil) {|new_class| ... } -> named_class
 *    Struct::new(*members, keyword_init: nil) -> anonymous_class
 *    Struct::new(*members, keyword_init: nil) {|new_class| ... } -> anonymous_class
 *    new_class::new(*members) -> instance_of_new_class
 *
 *  Each of the first two forms above calls \Struct::new
 *  and returns a new named class that is nested in class \Struct.
 *
 *  Each of the next two forms calls \Struct::new
 *  and returns a new anonymous class in the current namespace
 *  (not nested in class \Struct).
 *
 *  The last form is quite different;
 *  it calls method `\\::new` on a class that was returned by \Struct::new,
 *  and returns a new instance of that class.
 *  See [Instantiating the Created Class](rdoc-ref:Struct@Instantiating+the+Created+Class)
 *
 *  **Named \Class**
 *
 *  To create a named class, call \Struct.new with string argument `class_name`;
 *  the method returns a new class that is nested in class \Struct;
 *  this usage adds nothing to the current namespace:
 *
 *  ```
 *  Struct.new('Point', :x, :y) # => Struct::Point
 *  Struct::Point.new(2, 3)     # => #<struct Struct::Point x=2, y=3>
 *  ```
 *
 *  **\Class with Members**
 *
 *  To create a class with members, call \Struct.new
 *  with one or more symbol or string arguments `members`;
 *  the method returns a new class that has added setter and getter methods
 *  corresponding to the given `members`:
 *
 *  ```
 *  # Anonymous class.
 *  Point = Struct.new(:x, :y)      # => Point
 *  origin = Point.new(0, 0)        # => #<struct Point x=0, y=0>
 *  origin.x                        # => 0
 *  origin.y                        # => 0
 *  point = Point.new(2, 3)         # => #<struct Point x=2, y=3>
 *  point.x = 4
 *  point.y = 5
 *  point                           # => #<struct Point x=4, y=5>
 *  # Named class.
 *  Struct.new('Point', :x, :y)     # => Struct::Point
    point = Struct::Point.new(2, 3) # => #<struct Struct::Point x=2, y=3>
 *  ```
 *
 *  **Keyword And Positional Arguments**
 *
 *  With keyword `keyword_init` given as `nil` (the default),
 *  the constructor method in the created class
 *  may take either positional or keyword arguments:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  Point.new(2, 3)    # => #<struct Point x=2, y=3>
 *  Point.new(y: 3, x: 2)    # => #<struct Point x=2, y=3>
 *  ```
 *
 *  With keyword `keyword_init` given as `true`,
 *  the constructor may take only keyword arguments:
 *
 *  ```
 *  Point = Struct.new(:x, :y, keyword_init: true)
 *  Point.new(y: 3, x: 2) # => #<struct Point x=2, y=3>
 *  Point.new(2, 3)       # Raises ArgumentError.
 *  ```
 *
 *  With keyword `keyword_init` given as `false`,
 *  the constructor may take only positional arguments:
 *
 *  ```
 *  Point = Struct.new(:x, :y, keyword_init: false)
 *  Point.new(2, 3)       # => #<struct Point x=2, y=3>
 *  Point.new(y: 3, x: 2) # => #<struct Point x={y: 3, x: 2}, y=nil>  # Oops!
 *  ```
 *
 *  **Anonymous \Class**
 *
 *  It may be convenient to create an anonymous class
 *  and assign it to a constant in the current namespace.
 *
 *  The created class is in the current namespace (not nested in class \Struct):
 *  this usage adds nothing to the \Struct namespace.
 *
 *  ```
 *  Point = Struct.new(:x, :y) # => Point
 *  point = Point.new(2, 3)    # => #<struct Point x=2, y=3>
 *  Object::Point              # => Point           # In the current namespace.
 *  Struct::Point              # Raises NameError.  # Not nested in Struct.
 *  ```
 *
 *  **Memberless \Class**
 *
 *  A memberless class is created with no members.
 *  It provides a lightweight way to create objects that have a class identity
 *  and can be distinguished from other objects,
 *  but carry no automatically defined data.
 *
 *  Its uses include:
 *
 *  - Sentinel objects: Represent special values
 *    distinct from `nil`, `false`, or ordinary objects.
 *  - Unique markers: Provide recognizable objects
 *    for signaling special conditions or states.
 *  - Type identification: Provide distinct classes
 *    for grouping or identifying related objects.
 *
 *  For example:
 *
 *  ```
 *  Sentinel = Struct.new
 *  MISSING = Sentinel.new
 *  ```
 *
 *  Unlike a plain `Object.new`, the instance has a dedicated class,
 *  which can be useful when checking its type or defining behavior
 *  specific to the sentinel.
 *
 *  **Creating with a Block**
 *
 *  \Method \Struct.new may be called with a block.
 *
 *  The block is called with the created class, and returns that class.
 *  The block runs in the context of the created class,
 *  which means that within the block, `self` refers to the created class.
 *
 *  ```
 *  # Named class.
 *  Struct.new('Point', :x, :y) {|new_class| p new_class; p self } # => Struct::Point
 *  ```
 *
 *  Output:
 *
 *  ```
 *  Struct::Point
 *  Struct::Point
 *  ```
 *
 *  ```
 *  # Anonymous class.
 *  Point = Struct.new(:x, :y) {|new_class| p new_class; p self } # => Point
 *  ```
 *
 *  Output:
 *
 *  ```
 *  #<Class:0x0000027e6b8049e0>
 *  #<Class:0x0000027e6b8049e0>
 *  ```
 *
 *  The block may define methods for the new class:
 *
 *  ```
 *  Point = Struct.new(:x, :y) do
 *
 *    def origin?
 *      self == self.class.origin
 *    end
 *
 *    def self.origin
 *      new(0, 0)
 *    end
 *
 *    def distance
 *      Math.hypot(x, y)
 *    end
 *
 *    def radians
 *      Math.atan2(y, x)
 *    end
 *
 *    def degrees
 *      radians * 180.0 / Math::PI
 *    end
 *
 *  end # => Point
 *
 *  Point.origin             # => #<struct Point x=0, y=0>
 *  point = Point.new(0, 0)  # => #<struct Point x=0, y=0>
 *  point.origin?            # => true
 *  point.distance           # => 0.0
 *  point = Point.new(3, 4)  # => #<struct Point x=3, y=4>
 *  point.origin?            # => false
 *  point.distance           # => 5.0
 *  point = Point.new(0, -5) # => #<struct Point x=0, y=-5>
 *  point.distance           # => 5.0
 *  point.radians            # => -1.5707963267948966
 *  point.degrees            # => -90.0
 *  ```
 *
 */

static VALUE
rb_struct_s_def(int argc, VALUE *argv, VALUE super)
{
    VALUE name = Qnil, keyword_init = Qnil;
    VALUE opt;

    argc = rb_scan_args(argc, argv, "0*:", NULL, &opt);
    if (argc >= 1 && !SYMBOL_P(argv[0])) {
        name = argv[0];
        --argc;
        ++argv;
    }

    if (!NIL_P(opt)) {
        static ID keyword_ids[1];

        if (!keyword_ids[0]) {
            keyword_ids[0] = rb_intern("keyword_init");
        }
        rb_get_kwargs(opt, keyword_ids, 0, 1, &keyword_init);
        if (UNDEF_P(keyword_init)) {
            keyword_init = Qnil;
        }
        else if (RTEST(keyword_init)) {
            keyword_init = Qtrue;
        }
    }

    VALUE rest = rb_ident_hash_new();
    RBASIC_CLEAR_CLASS(rest);
    for (int i = 0; i < argc; i++) {
        VALUE mem = rb_to_symbol(argv[i]);
        if (rb_is_attrset_sym(mem)) {
            rb_raise(rb_eArgError, "invalid struct member: %"PRIsVALUE, mem);
        }
        if (RTEST(rb_hash_has_key(rest, mem))) {
            rb_raise(rb_eArgError, "duplicate member: %"PRIsVALUE, mem);
        }
        rb_hash_aset(rest, mem, Qtrue);
    }
    rest = rb_hash_keys(rest);
    RBASIC_CLEAR_CLASS(rest);
    OBJ_FREEZE(rest);

    VALUE klass = anonymous_struct(super);
    setup_struct(klass, rest);
    VALUE info_obj = RCLASS_STRUCT_INLINE_FIELD(klass);
    struct struct_info *info = RTYPEDDATA_GET_DATA(info_obj);
    RB_OBJ_WRITE(info_obj, &info->keyword_init, keyword_init);

    if (!NIL_P(name)) {
        struct_register_under(super, rb_str_to_str(name), klass);
    }

    rb_class_inherited(super, klass);

    if (rb_block_given_p()) {
        rb_mod_module_eval(0, 0, klass);
    }

    return klass;
}

static rb_len_t
num_members(VALUE klass)
{
    VALUE members;
    members = struct_s_members(klass);
    if (!RB_TYPE_P(members, T_ARRAY)) {
        rb_bug("broken members"); /* should never happen */
    }
    return RARRAY_LEN(members);
}

rb_len_t
rb_zjit_struct_num_members(VALUE klass)
{
    return num_members(klass);
}

/*
 */

struct struct_hash_set_arg {
    VALUE self;
    VALUE unknown_keywords;
    bool *found; // Data#initialize: which members were given
    rb_len_t missing_count;
};

static int rb_struct_pos(VALUE s, VALUE *name, bool name_only);
static VALUE deconstruct_keys(VALUE s, VALUE keys, bool name_only);
static int rb_struct_pos(VALUE s, VALUE *name, bool name_only);

static int
struct_hash_aset(VALUE key, VALUE val, struct struct_hash_set_arg *args, bool name_only)
{
    int i = rb_struct_pos(args->self, &key, name_only);
    if (i < 0) {
        if (!args->unknown_keywords) {
            args->unknown_keywords = rb_ary_new();
        }
        rb_ary_push(args->unknown_keywords, key);
    }
    else {
        rb_struct_modify(args->self);
        RSTRUCT_SET_RAW(args->self, i, val);
    }
    return i;
}

static int
struct_hash_set_i(VALUE key, VALUE val, VALUE arg)
{
    struct struct_hash_set_arg *args = (struct struct_hash_set_arg *)arg;
    struct_hash_aset(key, val, args, false);
    return ST_CONTINUE;
}

static VALUE
rb_struct_initialize_m(int argc, const VALUE *argv, VALUE self)
{
    VALUE klass = rb_obj_class(self);
    rb_struct_modify(self);
    rb_len_t n = RSTRUCT_LEN_RAW(self);
    if (argc == 0) {
        rb_mem_clear((VALUE *)RSTRUCT_CONST_PTR(self), n);
        return Qnil;
    }

    bool keyword_init = false;
    switch (rb_struct_s_keyword_init(klass)) {
      default:
        if (argc > 1 || !RB_TYPE_P(argv[0], T_HASH)) {
            rb_error_arity(argc, 0, 0);
        }
        keyword_init = true;
        break;
      case Qfalse:
        break;
      case Qnil:
        if (argc > 1 || !RB_TYPE_P(argv[0], T_HASH)) {
            break;
        }
        keyword_init = rb_keyword_given_p();
        break;
    }
    if (keyword_init) {
        struct struct_hash_set_arg arg = {
            .self = self,
        };
        rb_mem_clear((VALUE *)RSTRUCT_CONST_PTR(self), n);
        rb_hash_foreach(argv[0], struct_hash_set_i, (VALUE)&arg);
        if (UNLIKELY(arg.unknown_keywords)) {
            rb_raise(rb_eArgError, "unknown keywords: %"PRIsVALUE,
                     rb_ary_join(arg.unknown_keywords, rb_str_new2(", ")));
        }
    }
    else {
        if (n < argc) {
            rb_raise(rb_eArgError, "struct size differs");
        }
        for (rb_len_t i=0; i<argc; i++) {
            RSTRUCT_SET_RAW(self, i, argv[i]);
        }
        if (n > argc) {
            rb_mem_clear((VALUE *)RSTRUCT_CONST_PTR(self)+argc, n-argc);
        }
    }
    return Qnil;
}

VALUE
rb_struct_initialize(VALUE self, VALUE values)
{
    rb_struct_initialize_m(RARRAY_LENINT(values), RARRAY_CONST_PTR(values), self);
    if (rb_obj_is_kind_of(self, rb_cData)) OBJ_FREEZE(self);
    RB_GC_GUARD(values);
    return Qnil;
}

static VALUE *
struct_heap_alloc(VALUE st, size_t len)
{
    return ALLOC_N(VALUE, len);
}

STATIC_ASSERT(robject_rstruct_fields_offset, offsetof(struct RObject, as.extended) == offsetof(struct RStruct, fields_obj));

static inline bool
struct_embedded_p(rb_len_t n)
{
    size_t embedded_size = offsetof(struct RStruct, as.ary) + (sizeof(VALUE) * n);
    const rb_len_t embed_len_max = RSTRUCT_EMBED_LEN_MASK >> RSTRUCT_EMBED_LEN_SHIFT;
    return n > 0 && n <= embed_len_max && rb_gc_size_allocatable_p(embedded_size);
}

bool
rb_zjit_struct_embedded_p(rb_len_t num_members)
{
    return struct_embedded_p(num_members);
}

static VALUE
struct_alloc(VALUE klass)
{
    rb_len_t n = num_members(klass);
    size_t embedded_size = offsetof(struct RStruct, as.ary) + (sizeof(VALUE) * n);
    VALUE flags = T_STRUCT;

    if (struct_embedded_p(n)) {
        flags |= n << RSTRUCT_EMBED_LEN_SHIFT;

        VALUE st = rb_newobj(GET_EC(), klass, flags, ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_EXTENDED, true, embedded_size);
        RSTRUCT_SET_FIELDS_OBJ(st, 0);
        rb_mem_clear((VALUE *)RSTRUCT(st)->as.ary, n);

        return st;
    }
    else {
        VALUE obj = rb_newobj(GET_EC(), klass, flags, ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_EXTENDED, true, sizeof(struct RStruct));
        struct RStruct *st = RSTRUCT(obj);

        st->fields_obj = 0;
        st->as.heap.ptr = NULL;
        st->as.heap.len = 0;

        st->as.heap.ptr = struct_heap_alloc((VALUE)st, n);
        rb_mem_clear((VALUE *)st->as.heap.ptr, n);
        st->as.heap.len = n;

        return obj;
    }
}

// Whether `klass` allocates its instances with struct_alloc.
bool
rb_zjit_class_has_struct_allocator(VALUE klass)
{
    return rb_get_alloc_func(klass) == struct_alloc;
}

// The ID of the `index`th member of the Struct class `klass`. `index` must be in bounds
// according to rb_zjit_struct_num_members().
ID
rb_zjit_struct_member_id(VALUE klass, rb_len_t index)
{
    VALUE members = struct_s_members(klass);
    RUBY_ASSERT(RB_TYPE_P(members, T_ARRAY));
    RUBY_ASSERT(index >= 0 && index < RARRAY_LEN(members));
    return SYM2ID(RARRAY_AREF(members, index));
}

VALUE
rb_struct_alloc(VALUE klass, VALUE values)
{
    return rb_class_new_instance(RARRAY_LENINT(values), RARRAY_CONST_PTR(values), klass);
}

VALUE
rb_struct_new(VALUE klass, ...)
{
    VALUE tmpargs[16], *mem = tmpargs;
    int size, i;
    va_list args;

    size = rb_len2int(num_members(klass));
    if (size > numberof(tmpargs)) {
        tmpargs[0] = rb_ary_hidden_new(size);
        mem = RARRAY_PTR(tmpargs[0]);
    }
    va_start(args, klass);
    for (i=0; i<size; i++) {
        mem[i] = va_arg(args, VALUE);
    }
    va_end(args);

    return rb_class_new_instance(size, mem, klass);
}

static VALUE
struct_enum_size(VALUE s, VALUE args, VALUE eobj)
{
    return rb_struct_size(s);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    each {|value| ... } -> self
 *    each -> enumerator
 *
 *  With a block given, calls the block with the value of each member;
 *  returns `self`.
 *
 *  ```
 *  Customer = Struct.new(:name, :address)
 *  c = Customer.new("John Smith", "123 Street")
 *  c.freeze       # Freezes the struct, but not its values.
 *  c.name.frozen? # => false
 *  c.each {|value| value.freeze }
 *  c.name.frozen? # => true
 *  ```
 *
 *  With no block given, returns an Enumerator.
 */

static VALUE
rb_struct_each(VALUE s)
{
    rb_len_t i;

    RETURN_SIZED_ENUMERATOR(s, 0, 0, struct_enum_size);
    for (i=0; i<RSTRUCT_LEN_RAW(s); i++) {
        rb_yield(RSTRUCT_GET_RAW(s, i));
    }
    return s;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    each_pair {|name, value| ... } -> self
 *    each_pair -> enumerator
 *
 *  With a block given, calls the block with each name/value pair:
 *
 *  ```
 *  # Struct for URL query elements.
 *  Query = Struct.new(:page, :per_page, :sort, :order)
 *  query = Query.new(*%w[2 20 date desc])
 *  # => #<struct Query page="2", per_page="20", sort="date", order="desc">
 *  # Form query string.
 *  query.each_pair.map { |name, value| "#{name}=#{value}" }.join('&')
 *  # => "page=2&per_page=20&sort=date&order=desc"
 *  ```
 *
 *  With no block given, returns an Enumerator.
 */

static VALUE
rb_struct_each_pair(VALUE s)
{
    VALUE members;
    rb_len_t i;

    RETURN_SIZED_ENUMERATOR(s, 0, 0, struct_enum_size);
    members = rb_struct_members(s);
    if (rb_block_pair_yield_optimizable()) {
        for (i=0; i<RSTRUCT_LEN_RAW(s); i++) {
            VALUE key = rb_ary_entry(members, i);
            VALUE value = RSTRUCT_GET_RAW(s, i);
            rb_yield_values(2, key, value);
        }
    }
    else {
        for (i=0; i<RSTRUCT_LEN_RAW(s); i++) {
            VALUE key = rb_ary_entry(members, i);
            VALUE value = RSTRUCT_GET_RAW(s, i);
            rb_yield(rb_assoc_new(key, value));
        }
    }
    return s;
}

static VALUE
inspect_struct(VALUE s, VALUE prefix, int recur)
{
    VALUE cname = rb_class_path(rb_obj_class(s));
    VALUE members;
    VALUE str = prefix;
    rb_len_t i, len;
    char first = RSTRING_PTR(cname)[0];

    if (recur || first != '#') {
        rb_str_cat2(str, " ");
        rb_str_append(str, cname);
    }
    if (recur) {
        return rb_str_cat2(str, ":...>");
    }

    members = rb_struct_members(s);
    len = RSTRUCT_LEN_RAW(s);

    for (i=0; i<len; i++) {
        VALUE slot;
        ID id;

        if (i > 0) {
            rb_str_cat2(str, ", ");
        }
        else {
            rb_str_cat2(str, " ");
        }
        slot = RARRAY_AREF(members, i);
        id = SYM2ID(slot);
        if (rb_is_local_id(id) || rb_is_const_id(id)) {
            rb_str_append(str, rb_sym2str(slot));
        }
        else {
            rb_str_append(str, rb_inspect(slot));
        }
        rb_str_cat2(str, "=");
        rb_str_append(str, rb_inspect(RSTRUCT_GET_RAW(s, i)));
    }
    rb_str_cat2(str, ">");

    return str;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    inspect -> string
 *
 *  Returns a string representation of `self`:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  Point.new(3, 4).inspect # => "#<struct Point x=3, y=4>"
 *  Point.new(0, 5).inspect # => "#<struct Point x=0, y=5>"
 *  ```
 *
 */

static VALUE
rb_struct_inspect(VALUE s)
{
    return rb_exec_recursive(inspect_struct, s, rb_str_new2("#<struct"));
}

/*
 *  call-seq:
 *    to_a     -> array
 *
 *  Returns the values in +self+ as an array:
 *
 *    Customer = Struct.new(:name, :address, :zip)
 *    joe = Customer.new("Joe Smith", "123 Maple, Anytown NC", 12345)
 *    joe.to_a # => ["Joe Smith", "123 Maple, Anytown NC", 12345]
 *
 *  Related: #members.
 */

static VALUE
rb_struct_to_a(VALUE s)
{
    return rb_ary_new4(RSTRUCT_LEN_RAW(s), RSTRUCT_CONST_PTR(s));
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    to_h -> hash
 *    to_h {|name, value| ... } -> hash
 *
 *  Returns a hash containing a name/value pair for each member.
 *
 *  With no block given, returns a hash of the name/value pair for each member:
 *
 *  ```
 *  Customer = Struct.new(:name, :address, :zip)
 *  joe = Customer.new("Joe Smith", "123 Maple, Anytown NC", 12345)
 *  joe.to_h
 *  # => {name: "Joe Smith", address: "123 Maple, Anytown NC", zip: 12345}
 *  ```
 *
 *  With a block given, calls the block with the name/value pair for each member;
 *  the block should return a 2-element array,
 *  which becomes a key/value pair in the returned hash:
 *
 *  ```
 *  joe.to_h {|name, value| [name.upcase, value.to_s.upcase] }
 *  # => {NAME: "JOE SMITH", ADDRESS: "123 MAPLE, ANYTOWN NC", ZIP: "12345"}
 *  ```
 *
 *  Raises ArgumentError if the block returns an array that does not
 *  contain exactly two elements. Raises TypeError if the block returns
 *  an object that is not an array.
 */

static VALUE
rb_struct_to_h(VALUE s)
{
    VALUE h = rb_hash_new_capa(RSTRUCT_LEN_RAW(s));
    VALUE members = rb_struct_members(s);
    rb_len_t i;
    int block_given = rb_block_given_p();

    for (i=0; i<RSTRUCT_LEN_RAW(s); i++) {
        VALUE k = rb_ary_entry(members, i), v = RSTRUCT_GET_RAW(s, i);
        if (block_given)
            rb_hash_set_pair(h, rb_yield_values(2, k, v));
        else
            rb_hash_aset(h, k, v);
    }
    return h;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    deconstruct_keys(array_or_nil) -> hash
 *
 *  With an array of names and indexes given,
 *  returns a hash whose keys are the given names and indexes,
 *  and whose values are the values in `self` for those names and indexes:
 *
 *  ```
 *  Rectangle = Struct.new(:x, :y, :width, :height)
 *  rect = Rectangle.new(2, 4, 10, 20)
 *  # => #<struct Rectangle x=2, y=4, width=10, height=20>
 *  rect.deconstruct_keys([3, 2, :x, 'height'])
 *  # => {3 => 20, 2 => 10, x: 2, "height" => 20}
 *  rect.deconstruct_keys([-3, -2, :x, 'height'])
 *  # => {-3 => 4, -2 => 10, x: 2, "height" => 20}
 *  ```
 *
 *  With `nil` given, equivalent to #to_h:
 *
 *  ```
 *  rect.deconstruct_keys(nil)
 *  # => {x: 2, y: 4, width: 10, height: 20}
 *  ```
 *
 */
static VALUE
rb_struct_deconstruct_keys(VALUE s, VALUE keys)
{
    return deconstruct_keys(s, keys, false);
}

static VALUE
deconstruct_keys(VALUE s, VALUE keys, bool name_only)
{
    VALUE h;
    rb_len_t i;

    if (NIL_P(keys)) {
        return rb_struct_to_h(s);
    }
    if (UNLIKELY(!RB_TYPE_P(keys, T_ARRAY))) {
        rb_raise(rb_eTypeError,
                 "wrong argument type %"PRIsVALUE" (expected Array or nil)",
                 rb_obj_class(keys));

    }
    if (RSTRUCT_LEN_RAW(s) < RARRAY_LEN(keys)) {
        return rb_hash_new();
    }
    h = rb_hash_new_capa(RARRAY_LEN(keys));
    for (i=0; i<RARRAY_LEN(keys); i++) {
        VALUE key = RARRAY_AREF(keys, i);
        int i = rb_struct_pos(s, &key, name_only);
        if (i < 0) {
            return h;
        }
        rb_hash_aset(h, key, RSTRUCT_GET_RAW(s, i));
    }
    return h;
}

/* :nodoc: */
VALUE
rb_struct_init_copy(VALUE copy, VALUE s)
{
    rb_len_t i, len;

    if (!OBJ_INIT_COPY(copy, s)) return copy;
    if (RSTRUCT_LEN_RAW(copy) != RSTRUCT_LEN_RAW(s)) {
        rb_raise(rb_eTypeError, "struct size mismatch");
    }

    for (i=0, len=RSTRUCT_LEN_RAW(copy); i<len; i++) {
        RSTRUCT_SET_RAW(copy, i, RSTRUCT_GET_RAW(s, i));
    }

    return copy;
}

static int
rb_struct_pos(VALUE s, VALUE *name, bool name_only)
{
    rb_len_t i;
    VALUE idx = *name;

    if (SYMBOL_P(idx)) {
        return struct_member_pos(s, idx);
    }
    else if (name_only || RB_TYPE_P(idx, T_STRING)) {
        idx = rb_check_symbol(name);
        if (NIL_P(idx)) return -1;
        return struct_member_pos(s, idx);
    }
    else {
        rb_len_t len;
        i = NUM2LEN(idx);
        len = RSTRUCT_LEN_RAW(s);
        if (i < 0) {
            if (i + len < 0) {
                *name = LEN2NUM(i);
                return -1;
            }
            i += len;
        }
        else if (len <= i) {
            *name = LEN2NUM(i);
            return -1;
        }
        return (int)i;
    }
}

static void
invalid_struct_pos(VALUE s, VALUE idx)
{
    if (RB_INTEGER_TYPE_P(idx)) {
        rb_len_t i = NUM2LEN(idx), len = RSTRUCT_LEN_RAW(s);
        if (i < 0) {
            rb_raise(rb_eIndexError, "offset %"PRIdLEN" too small for struct(size:%"PRIdLEN")",
                     i, len);
        }
        else {
            rb_raise(rb_eIndexError, "offset %"PRIdLEN" too large for struct(size:%"PRIdLEN")",
                     i, len);
        }
    }
    else {
        rb_name_err_raise("no member '%1$s' in struct", s, idx);
    }
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    self[name] -> object
 *    self[n] -> object
 *
 *  Returns a value from `self`.
 *
 *  With symbol or string argument `name` given,
 *  returns the value for the named member:
 *
 *  ```
 *  Rectangle = Struct.new(:x, :y, :width, :height)
 *  rect = Rectangle.new(2, 4, 10, 20)
 *  # => #<struct Rectangle x=2, y=4, width=10, height=20>
 *  rect['x'] # => 2
 *  rect[:y]  # => 4
 *  rect[:z]  # Raises NameError: no member 'z' in struct.
 *  ```
 *
 *  With non-negative integer argument `n` given,
 *  returns the `n`th value from `self`:
 *
 *  ```
 *  rect[0]   # => 2
 *  rect[3]   # => 20
 *  rect[4]   # Raises IndexError: offset 4 too large for struct(size:4).
 *  ```
 *
 *  With negative integer argument `n` given,
 *  counts backward from the last value:
 *
 *  ```
 *  rect[-1]  # => 20
 *  rect[-3]  # => 4
 *  rect[-5]  # Raises IndexError: offset -5 too small for struct(size:4).
 *  ```
 *
 */

VALUE
rb_struct_aref(VALUE s, VALUE idx)
{
    int i = rb_struct_pos(s, &idx, false);
    if (i < 0) invalid_struct_pos(s, idx);
    return RSTRUCT_GET_RAW(s, i);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    self[name] = value -> value
 *    self[n] = value -> value
 *
 *  Assigns a value to a member of `self`; returns the value.
 *
 *  With symbol or string argument `name` given, assigns the given `value`
 *  to the named member:
 *
 *  ```
 *  Rectangle = Struct.new(:x, :y, :width, :height)
 *  rect = Rectangle.new(2, 4, 10, 20)
 *  # => #<struct Rectangle x=2, y=4, width=10, height=20>
 *  rect['x'] = 3 # => 3
 *  rect[:y] = 5  # => 5
 *  rect
 *  # => #<struct Rectangle x=3, y=5, width=10, height=20>
 *  rect[:z] = 0  # Raises NameError: no member 'z' in struct.
 *  ```
 *
 *  With non-negative integer argument `n` given,
 *  assigns the given `value`
 *  to the `n`-th member of `self`:
 *
 *  ```
 *  rect[0] = 4   # => 4
 *  rect[3] = 50  # => 50
 *  rect
 *  # => #<struct Rectangle x=4, y=5, width=10, height=50>
 *  rect[4] = 1   # Raises IndexError: offset 4 too large for struct(size:4).
 *  ```
 *
 *  With negative integer argument `n` given,
 *  counts backward from the last member in `self`:
 *
 *  ```
 *  rect[-1] = 40 # => 40
 *  rect[-4] = 7  # => 7
 *  rect
 *  # => #<struct Rectangle x=7, y=5, width=10, height=40>
 *  rect[-5] = 1  # Raises IndexError: offset -5 too small for struct(size:4).
 *  ```
 *
 */

VALUE
rb_struct_aset(VALUE s, VALUE idx, VALUE val)
{
    int i = rb_struct_pos(s, &idx, false);
    if (i < 0) invalid_struct_pos(s, idx);
    rb_struct_modify(s);
    RSTRUCT_SET_RAW(s, i, val);
    return val;
}

FUNC_MINIMIZED(VALUE rb_struct_lookup(VALUE s, VALUE idx));
NOINLINE(static VALUE rb_struct_lookup_default(VALUE s, VALUE idx, VALUE notfound, bool name_only));

VALUE
rb_struct_lookup(VALUE s, VALUE idx)
{
    return rb_struct_lookup_default(s, idx, Qnil, false);
}

static VALUE
rb_struct_lookup_default(VALUE s, VALUE idx, VALUE notfound, bool name_only)
{
    int i = rb_struct_pos(s, &idx, name_only);
    if (i < 0) return notfound;
    return RSTRUCT_GET_RAW(s, i);
}

static VALUE
struct_entry(VALUE s, rb_len_t n)
{
    return rb_struct_aref(s, LEN2NUM(n));
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    values_at(*indexes) -> array
 *    values_at(range) -> array
 *
 *  Returns an array of values from `self`.
 *
 *  With integer arguments `indexes` given,
 *  returns an array containing the value `self[n]` for each integer `n` in `indexes`:
 *
 *  ```
 *  Customer = Struct.new(:name, :address, :zip)
 *  joe = Customer.new("Joe Smith", "123 Maple, Anytown NC", 12345)
 *  joe.values_at(0, 2)   # => ["Joe Smith", 12345]
 *  joe.values_at(2, 0)   # => [12345, "Joe Smith"]
 *  joe.values_at(3)      # Raises IndexError: offset 3 too large for struct(size:3).
 *  ```
 *
 *  Just as for #[], counts backward from the last member for negative index:
 *
 *  ```
 *  joe.values_at(-2, -1) # => ["123 Maple, Anytown NC", 12345]
 *  joe.values_at(-4)     # Raises IndexError: offset -4 too small for struct(size:3).
 *  ```
 *
 *  With integer Range argument `range` given,
 *  returns an array containing the value for each index covered by the range:
 *
 *  ```
 *  joe.values_at(0..2)   # => ["Joe Smith", "123 Maple, Anytown NC", 12345]
 *  joe.values_at(-3..-1) # => ["Joe Smith", "123 Maple, Anytown NC", 12345]
 *  joe.values_at(-4..-2) # Raises RangeError: -4..-2 out of range.
 *  ```
 *
 *  For positive indexes in the range, fills the array with `nil` values as needed:
 *
 *  ```
 *  joe.values_at(-2..5)  # => ["123 Maple, Anytown NC", 12345, nil, nil, nil]
 *  ```
 *
 */

static VALUE
rb_struct_values_at(int argc, VALUE *argv, VALUE s)
{
    return rb_get_values_at(s, RSTRUCT_LEN_RAW(s), argc, argv, struct_entry);
}

/*
 *  call-seq:
 *    select {|value| ... } -> array
 *    select -> enumerator
 *
 *  With a block given, returns an array of values from +self+
 *  for which the block returns a truthy value:
 *
 *    Customer = Struct.new(:name, :address, :zip)
 *    joe = Customer.new("Joe Smith", "123 Maple, Anytown NC", 12345)
 *    a = joe.select {|value| value.is_a?(String) }
 *    a # => ["Joe Smith", "123 Maple, Anytown NC"]
 *    a = joe.select {|value| value.is_a?(Integer) }
 *    a # => [12345]
 *
 *  With no block given, returns an Enumerator.
 */

static VALUE
rb_struct_select(int argc, VALUE *argv, VALUE s)
{
    VALUE result;
    rb_len_t i;

    rb_check_arity(argc, 0, 0);
    RETURN_SIZED_ENUMERATOR(s, 0, 0, struct_enum_size);
    result = rb_ary_new();
    for (i = 0; i < RSTRUCT_LEN_RAW(s); i++) {
        if (RTEST(rb_yield(RSTRUCT_GET_RAW(s, i)))) {
            rb_ary_push(result, RSTRUCT_GET_RAW(s, i));
        }
    }

    return result;
}

static VALUE
recursive_equal(VALUE s, VALUE s2, int recur)
{
    rb_len_t i, len;

    if (recur) return Qtrue; /* Subtle! */
    len = RSTRUCT_LEN_RAW(s);
    for (i=0; i<len; i++) {
        if (!rb_equal(RSTRUCT_GET_RAW(s, i), RSTRUCT_GET_RAW(s2, i))) return Qfalse;
    }
    return Qtrue;
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    self == other -> true or false
 *
 *  Returns whether each of the following is true:
 *
 *  - `self.class == other.class`.
 *  - For each member `name`, `self[name] == other[name]`.
 *
 *  Examples:
 *
 *  ```
 *  Point_0 = Struct.new(:x, :y)
 *  point_0 = Point_0.new(2, 3) # => #<struct Point_0 x=2, y=3>
 *  point_1 = Point_0.new(2, 3) # => #<struct Point_0 x=2, y=3>
 *  point_0 == point_1          # => true   # All good.
 *
 *  Point_1 = Struct.new(:x, :y)
 *  point_2 = Point_1.new(2, 3) # => #<struct Point_1 x=2, y=3>
 *  point_0 == point_2          # => false  # Different classes.
 *
 *  point_3 = Point_1.new(3, 2) # => #<struct Point_1 x=3, y=2>
 *  point_2 == point_3          # => false  # Same class, different values.
 *
 *  i = Point_0.new(2, 3)       # => #<struct Point_0 x=2, y=3>
 *  f = Point_0.new(2.0, 3.0)   # => #<struct Point_0 x=2.0, y=3.0>
 *  i == f                      # => true   # Because 2 == 2.0 and 3 == 3.0.
 *  i.eql? f                    # => false  # Because 2.eql? 2.0 is false.
 *  ```
 *
 *  Related: #eql?.
 */

static VALUE
rb_struct_equal(VALUE s, VALUE s2)
{
    if (s == s2) return Qtrue;
    if (!RB_TYPE_P(s2, T_STRUCT)) return Qfalse;
    if (rb_obj_class(s) != rb_obj_class(s2)) return Qfalse;
    if (RSTRUCT_LEN_RAW(s) != RSTRUCT_LEN_RAW(s2)) {
        rb_bug("inconsistent struct"); /* should never happen */
    }

    return rb_exec_recursive_paired(recursive_equal, s, s2, s2);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    hash -> integer
 *
 *  Returns the integer hash value for `self`.
 *
 *  Two objects have the same hash value (and will compare using #eql?)
 *  if they are of the same class and have the same content:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  point = Point.new(3, 4)            # => #<struct Point x=3, y=4>
 *  point.hash == Point.new(3, 4).hash # => true
 *  point.hash == Point.new(3, 5).hash # => false
 *  ```
 *
 */

static VALUE
rb_struct_hash(VALUE s)
{
    rb_len_t i, len;
    st_index_t h;
    VALUE n;

    h = rb_hash_start(rb_hash(rb_obj_class(s)));
    len = RSTRUCT_LEN_RAW(s);
    for (i = 0; i < len; i++) {
        n = rb_hash(RSTRUCT_GET_RAW(s, i));
        h = rb_hash_uint(h, NUM2LONG(n));
    }
    h = rb_hash_end(h);
    return ST2FIX(h);
}

static VALUE
recursive_eql(VALUE s, VALUE s2, int recur)
{
    rb_len_t i, len;

    if (recur) return Qtrue; /* Subtle! */
    len = RSTRUCT_LEN_RAW(s);
    for (i=0; i<len; i++) {
        if (!rb_eql(RSTRUCT_GET_RAW(s, i), RSTRUCT_GET_RAW(s2, i))) return Qfalse;
    }
    return Qtrue;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    eql?(other) -> true or false
 *
 *  Returns whether each of the following is true:
 *
 *  - `self.class == other.class`.
 *  - For each member `name`, `self[name].eql?(other[name])`.
 *
 *  Examples:
 *
 *  ```
 *  Point_0 = Struct.new(:x, :y)
 *  point_0 = Point_0.new(2, 3) # => #<struct Point_0 x=2, y=3>
 *  point_1 = Point_0.new(2, 3) # => #<struct Point_0 x=2, y=3>
 *  point_0.eql?(point_1)       # => true   # All good.
 *
 *  Point_1 = Struct.new(:x, :y)
 *  point_2 = Point_1.new(2, 3) # => #<struct Point_1 x=2, y=3>
 *  point_0.eql?(point_2)       # => false  # Different classes.
 *
 *  point_3 = Point_1.new(3, 2) # => #<struct Point_1 x=3, y=2>
 *  point_2.eql?(point_3)       # => false  # Same class, different values.
 *
 *  i = Point_0.new(2, 3)       # => #<struct Point_0 x=2, y=3>
 *  f = Point_0.new(2.0, 3.0)   # => #<struct Point_0 x=2.0, y=3.0>
 *  i.eql? f                    # => false  # Because 2.eql? 2.0 is false.
 *  i == f                      # => true   # Because 2 == 2.0 and 3 == 3.0.
 *  ```
 *
 *  Related: #==.
 */

static VALUE
rb_struct_eql(VALUE s, VALUE s2)
{
    if (s == s2) return Qtrue;
    if (!RB_TYPE_P(s2, T_STRUCT)) return Qfalse;
    if (rb_obj_class(s) != rb_obj_class(s2)) return Qfalse;
    if (RSTRUCT_LEN_RAW(s) != RSTRUCT_LEN_RAW(s2)) {
        rb_bug("inconsistent struct"); /* should never happen */
    }

    return rb_exec_recursive_paired(recursive_eql, s, s2, s2);
}

/*
 *  call-seq:
 *    size -> integer
 *
 *  Returns the number of members.
 *
 *    Customer = Struct.new(:name, :address, :zip)
 *    joe = Customer.new("Joe Smith", "123 Maple, Anytown NC", 12345)
 *    joe.size #=> 3
 *
 */

VALUE
rb_struct_size(VALUE s)
{
    return LEN2NUM(RSTRUCT_LEN_RAW(s));
}

/*
 * :markup: markdown
 *
 *  call-seq:
 *    dig(name, *identifiers) -> object
 *    dig(n, *identifiers) -> object
 *
 *  Finds and returns an object among nested objects.
 *  The nested objects may be instances of various classes.
 *  See {Dig Methods}[rdoc-ref:dig_methods.rdoc].
 *
 *  With symbol or string argument `name` given,
 *  returns the object specified by `name` and `identifiers`:
 *
 *  ```
 *  Foo = Struct.new(:a)
 *  x = Foo.new({b: [1, 2, 3]})
 *  # => #<struct Foo a={b: [1, 2, 3]}>
 *  y = Foo.new(x)
 *  # => #<struct Foo a=#<struct Foo a={b: [1, 2, 3]}>>
 *  y.dig('a')           # => #<struct Foo a={b: [1, 2, 3]}>
 *  y.dig(:a, :a)        # => {b: [1, 2, 3]}
 *  y.dig(:a, :a, :b)    # => [1, 2, 3]
 *  y.dig(:a, :a, :b, 0) # => 1
 *  y.dig(:b, 0)         # => nil
 *  ```
 *
 *  With non-negative integer argument `n` given,
 *  returns the object specified by `n` and `identifiers`:
 *
 *  ```
 *  y.dig(0)
 *  # => #<struct Foo a={b: [1, 2, 3]}>
 *  ```
 *
 *  With negative integer argument `n` given,
 *  counts backward from the last member in `self`:
 *
 *  ```
 *  y.dig(-1)
 *  # => #<struct Foo a={b: [1, 2, 3]}>
 *  ```
 *
 */

static VALUE
rb_struct_dig(int argc, VALUE *argv, VALUE self)
{
    rb_check_arity(argc, 1, UNLIMITED_ARGUMENTS);
    self = rb_struct_lookup(self, *argv);
    if (!--argc) return self;
    ++argv;
    return rb_obj_dig(argc, argv, self, Qnil);
}

/*
 *  Document-class: Data
 *
 *  Class \Data provides a convenient way to define simple classes
 *  for value-alike objects.
 *
 *  The simplest example of usage:
 *
 *     Measure = Data.define(:amount, :unit)
 *
 *     # Positional arguments constructor is provided
 *     distance = Measure.new(100, 'km')
 *     #=> #<data Measure amount=100, unit="km">
 *
 *     # Keyword arguments constructor is provided
 *     weight = Measure.new(amount: 50, unit: 'kg')
 *     #=> #<data Measure amount=50, unit="kg">
 *
 *     # Alternative form to construct an object:
 *     speed = Measure[10, 'mPh']
 *     #=> #<data Measure amount=10, unit="mPh">
 *
 *     # Works with keyword arguments, too:
 *     area = Measure[amount: 1.5, unit: 'm^2']
 *     #=> #<data Measure amount=1.5, unit="m^2">
 *
 *     # Argument accessors are provided:
 *     distance.amount #=> 100
 *     distance.unit #=> "km"
 *
 *  Constructed object also has a reasonable definitions of #==
 *  operator, #to_h hash conversion, and #deconstruct / #deconstruct_keys
 *  to be used in pattern matching.
 *
 *  ::define method accepts an optional block and evaluates it in
 *  the context of the newly defined class. That allows to define
 *  additional methods:
 *
 *     Measure = Data.define(:amount, :unit) do
 *       def <=>(other)
 *         return unless other.is_a?(self.class) && other.unit == unit
 *         amount <=> other.amount
 *       end
 *
 *       include Comparable
 *     end
 *
 *     Measure[3, 'm'] < Measure[5, 'm'] #=> true
 *     Measure[3, 'm'] < Measure[5, 'kg']
 *     # comparison of Measure with Measure failed (ArgumentError)
 *
 *  Data provides no member writers, or enumerators: it is meant
 *  to be a storage for immutable atomic values. But note that
 *  if some of data members is of a mutable class, Data does no additional
 *  immutability enforcement:
 *
 *     Event = Data.define(:time, :weekdays)
 *     event = Event.new('18:00', %w[Tue Wed Fri])
 *     #=> #<data Event time="18:00", weekdays=["Tue", "Wed", "Fri"]>
 *
 *     # There is no #time= or #weekdays= accessors, but changes are
 *     # still possible:
 *     event.weekdays << 'Sat'
 *     event
 *     #=> #<data Event time="18:00", weekdays=["Tue", "Wed", "Fri", "Sat"]>
 *
 *  See also Struct, which is a similar concept, but has more
 *  container-alike API, allowing to change contents of the object
 *  and enumerate it.
 */

/*
 * :markup: markdown
 *
 * call-seq:
 *   define(*members) -> new_class
 *   define(*members) {|new_class| ... } -> new_class
 *
 * Returns a new class that is subclass of \Data;
 * each of the given `members` must be a symbol or a string:
 *
 * ```
 * Point = Data.define('x', :y) # => Point
 * ```
 *
 * The new class itself has these singleton methods:
 *
 * ```
 * Point.new(3, 5) # => #<data Point x=3, y=5>
 * Point[4, 3]     # => #<data Point x=4, y=3>  # ::[] is a shorthand for ::new.
 * Point.inspect   # => "Point"
 * Point.members   # => [:x, :y]
 * ```
 *
 * An instance of the new class has a method for each of the `members`
 * given when the class was created:
 *
 * ```
 * point = Point.new(2, 4) # => #<data Point x=2, y=4>
 * point.x                 # => 2
 * point.y                 # => 4
 * ```
 *
 * These may be called with positional arguments or with keyword arguments:
 *
 * ```
 * point = Point.new(3, 4)       # => #<data Point x=3, y=4>
 * point = Point.new(y: 4, x: 3) # => #<data Point x=3, y=4>
 * ```
 *
 * The instance also has these automatically generated methods:
 *
 * - #deconstruct
 * - #deconstruct_keys
 * - #members
 * - #to_h
 * - #with
 *
 * With a block given, calls the block with the new class
 * and returns the new class;
 * the block executes in the context of the new class,
 * which means that within the block, `self` is the new class.
 *
 * The block may define methods for the new class:
 *
 * ```
 * Point = Data.define(:x, :y) do
 *
 *   def origin?
 *     self == self.class.origin
 *   end
 *
 *   def self.origin
 *     new(0, 0)
 *   end
 *
 *   def distance
 *     Math.hypot(x, y)
 *   end
 *
 *   def radians
 *     Math.atan2(y, x)
 *   end
 *
 *   def degrees
 *     radians * 180.0 / Math::PI
 *   end
 *
 * end # => Point
 *
 * Point.origin            # => #<data Point x=0, y=0>
 * point = Point.new(0, 0) # => #<data Point x=0, y=0>
 * point.origin?           # => true
 * point.distance          # => 0.0
 * point = Point.new(3, 4) # => #<data Point x=3, y=4>
 * point.origin?           # => false
 * point.distance          # => 5.0
 * point = Point.new(0, 5) # => #<data Point x=0, y=5>
 * point.distance          # => 5.0
 * point.radians           # => 1.5707963267948966  # Math.PI / 2
 * point.degrees           # => 90.0
 * ```
 *
 * Note that a class may be created with no members.
 * The principal benefit of such a class is providing a lightweight,
 * distinct type that has equality and immutability semantics.
 *
 * Example:
 *
 * ```
 * require 'net/http'
 *
 * class HTTPFetcher
 *   Response = Data.define(:body)
 *   NotFound = Data.define
 *
 *   def self.fetch(url)
 *     response = Net::HTTP.get_response(URI(url))
 *
 *     case response
 *     when Net::HTTPSuccess
 *       Response[response.body]
 *     when Net::HTTPNotFound
 *       NotFound[]
 *     else
 *       raise "Unexpected response: #{response.code}"
 *     end
 *   end
 * end
 *
 * result = HTTPFetcher.fetch("https://example.com")
 * case result
 * in HTTPFetcher::Response(body:)
 *   puts body.size
 * in HTTPFetcher::NotFound
 *   puts "Not found"
 * end
 * ```
 *
 */

static VALUE
rb_data_s_def(int argc, VALUE *argv, VALUE super)
{
    VALUE rest = rb_ident_hash_new();
    RBASIC_CLEAR_CLASS(rest);
    for (int i = 0; i < argc; i++) {
        VALUE mem = rb_to_symbol(argv[i]);
        if (rb_is_attrset_sym(mem)) {
            rb_raise(rb_eArgError, "invalid data member: %"PRIsVALUE, mem);
        }
        if (RTEST(rb_hash_has_key(rest, mem))) {
            rb_raise(rb_eArgError, "duplicate member: %"PRIsVALUE, mem);
        }
        rb_hash_aset(rest, mem, Qtrue);
    }
    rest = rb_hash_keys(rest);
    RBASIC_CLEAR_CLASS(rest);
    OBJ_FREEZE(rest);

    VALUE klass = anonymous_struct(super);
    setup_data(klass, rest);

    rb_class_inherited(super, klass);

    if (rb_block_given_p()) {
        rb_mod_module_eval(0, 0, klass);
    }

    return klass;
}

VALUE
rb_data_define(VALUE super, ...)
{
    va_list ar;
    VALUE ary;
    va_start(ar, super);
    ary = struct_make_members_list(ar);
    va_end(ar);
    if (!super) super = rb_cData;
    VALUE klass = setup_data(anonymous_struct(super), ary);
    rb_vm_register_global_object(klass);
    rb_class_inherited(super, klass);
    return klass;
}

static int
data_hash_set_i(VALUE key, VALUE val, VALUE arg)
{
    struct struct_hash_set_arg *args = (struct struct_hash_set_arg *)arg;
    int i = struct_hash_aset(key, val, args, true);
    if (i >= 0 && !args->found[i]) {
        args->found[i] = true;
        args->missing_count--;
    }
    return ST_CONTINUE;
}

/*
 *  call-seq:
 *    DataClass::members -> array_of_symbols
 *
 *  Returns an array of member names of the data class:
 *
 *     Measure = Data.define(:amount, :unit)
 *     Measure.members # => [:amount, :unit]
 *
 */

#define rb_data_s_members_m rb_struct_s_members_m


/*
 * call-seq:
 *   new(*args) -> instance
 *   new(**kwargs) -> instance
 *   ::[](*args) -> instance
 *   ::[](**kwargs) -> instance
 *
 *  Constructors for classes defined with ::define accept both positional and
 *  keyword arguments.
 *
 *     Measure = Data.define(:amount, :unit)
 *
 *     Measure.new(1, 'km')
 *     #=> #<data Measure amount=1, unit="km">
 *     Measure.new(amount: 1, unit: 'km')
 *     #=> #<data Measure amount=1, unit="km">
 *
 *     # Alternative shorter initialization with []
 *     Measure[1, 'km']
 *     #=> #<data Measure amount=1, unit="km">
 *     Measure[amount: 1, unit: 'km']
 *     #=> #<data Measure amount=1, unit="km">
 *
 *  All arguments are mandatory (unlike Struct), and converted to keyword arguments:
 *
 *     Measure.new(amount: 1)
 *     # in `initialize': missing keyword: :unit (ArgumentError)
 *
 *     Measure.new(1)
 *     # in `initialize': missing keyword: :unit (ArgumentError)
 *
 *  Note that <tt>Measure#initialize</tt> always receives keyword arguments, and that
 *  mandatory arguments are checked in +initialize+, not in +new+. This can be
 *  important for redefining initialize in order to convert arguments or provide
 *  defaults:
 *
 *     Measure = Data.define(:amount, :unit)
 *     class Measure
 *       NONE = Data.define
 *
 *       def initialize(amount:, unit: NONE.new)
 *         super(amount: Float(amount), unit:)
 *       end
 *     end
 *
 *     Measure.new('10', 'km') # => #<data Measure amount=10.0, unit="km">
 *     Measure.new(10_000)     # => #<data Measure amount=10000.0, unit=#<data Measure::NONE>>
 *
 */

static VALUE
rb_data_initialize_m(int argc, const VALUE *argv, VALUE self)
{
    rb_struct_modify(self);
    rb_len_t num_members = RSTRUCT_LEN_RAW(self);

    if (argc == 0) {
        if (num_members > 0) {
            rb_exc_raise(rb_keyword_error_new("missing", struct_s_members(rb_obj_class(self))));
        }
        OBJ_FREEZE(self);
        return Qnil;
    }
    if (argc > 1 || !RB_TYPE_P(argv[0], T_HASH)) {
        rb_error_arity(argc, 0, 0);
    }

    VALUE found_buffer = 0;
    bool *found = NULL;
    if (num_members > 0) {
        found = ALLOCV_N(bool, found_buffer, num_members);
        MEMZERO(found, bool, num_members);
    }
    struct struct_hash_set_arg arg = {
        .self = self,
        .found = found,
        .missing_count = num_members,
    };
    rb_mem_clear((VALUE *)RSTRUCT_CONST_PTR(self), num_members);
    rb_hash_foreach(argv[0], data_hash_set_i, (VALUE)&arg);

    // Freeze early before potentially raising, so that we don't leave an
    // unfrozen copy on the heap, which could get exposed via ObjectSpace.
    OBJ_FREEZE(self);
    if (UNLIKELY(arg.missing_count > 0)) {
        VALUE members = struct_s_members(rb_obj_class(self));
        RUBY_ASSERT(RARRAY_LEN(members) == num_members);
        VALUE missing = rb_ary_new_capa(arg.missing_count);
        for (rb_len_t i = 0; i < num_members; i++) {
            if (!found[i]) rb_ary_push(missing, RARRAY_AREF(members, i));
        }
        RUBY_ASSERT(RARRAY_LEN(missing) == arg.missing_count, "missing_count=%"PRIdLEN" but %"PRIdLEN, arg.missing_count, RARRAY_LEN(missing));
        rb_exc_raise(rb_keyword_error_new("missing", missing));
    }

    ALLOCV_END(found_buffer);
    if (UNLIKELY(arg.unknown_keywords)) {
        rb_exc_raise(rb_keyword_error_new("unknown", arg.unknown_keywords));
    }

    return Qnil;
}

/* :nodoc: */
static VALUE
rb_data_init_copy(VALUE copy, VALUE s)
{
    copy = rb_struct_init_copy(copy, s);
    RB_OBJ_FREEZE(copy);
    return copy;
}

/*
 *  call-seq:
 *   with(**kwargs) -> instance
 *
 *  Returns a shallow copy of +self+ --- the instance variables of
 *  +self+ are copied, but not the objects they reference.
 *
 *  If the method is supplied any keyword arguments, the copy will
 *  be created with the respective field values updated to use the
 *  supplied keyword argument values. Note that it is an error to
 *  supply a keyword that the Data class does not have as a member.
 *
 *    Point = Data.define(:x, :y)
 *
 *    origin = Point.new(x: 0, y: 0)
 *
 *    up = origin.with(x: 1)
 *    right = origin.with(y: 1)
 *    up_and_right = up.with(y: 1)
 *
 *    p origin       # #<data Point x=0, y=0>
 *    p up           # #<data Point x=1, y=0>
 *    p right        # #<data Point x=0, y=1>
 *    p up_and_right # #<data Point x=1, y=1>
 *
 *    out = origin.with(z: 1) # ArgumentError: unknown keyword: :z
 *    some_point = origin.with(1, 2) # ArgumentError: expected keyword arguments, got positional arguments
 *
 */

static VALUE
rb_data_with(int argc, const VALUE *argv, VALUE self)
{
    VALUE kwargs;
    rb_scan_args(argc, argv, "0:", &kwargs);
    if (NIL_P(kwargs)) {
        return self;
    }

    VALUE h = rb_struct_to_h(self);
    rb_hash_update_by(h, kwargs, 0);
    return rb_class_new_instance_kw(1, &h, rb_obj_class(self), TRUE);
}

/*
 *  call-seq:
 *    inspect -> string
 *    to_s -> string
 *
 *  Returns a string representation of +self+:
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    distance = Measure[10, 'km']
 *
 *    p distance  # uses #inspect underneath
 *    #<data Measure amount=10, unit="km">
 *
 *    puts distance  # uses #to_s underneath, same representation
 *    #<data Measure amount=10, unit="km">
 *
 */

static VALUE
rb_data_inspect(VALUE s)
{
    return rb_exec_recursive(inspect_struct, s, rb_str_new2("#<data"));
}

/*
 *  call-seq:
 *    self == other -> true or false
 *
 *  Returns whether +other+ is the same class as +self+, and all members are
 *  equal.
 *
 *  Examples:
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    Measure[1, 'km'] == Measure[1, 'km'] #=> true
 *    Measure[1, 'km'] == Measure[2, 'km'] #=> false
 *    Measure[1, 'km'] == Measure[1, 'm']  #=> false
 *
 *    Measurement = Data.define(:amount, :unit)
 *    # Even though Measurement and Measure have the same "shape"
 *    # their instances are never equal
 *    Measure[1, 'km'] == Measurement[1, 'km'] #=> false
 */

#define rb_data_equal rb_struct_equal

/*
 *  call-seq:
 *    self.eql?(other) -> true or false
 *
 *  Equality check that is used when two items of data are keys of a Hash.
 *
 *  The subtle difference with #== is that members are also compared with their
 *  #eql? method, which might be important in some cases:
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    Measure[1, 'km'] == Measure[1.0, 'km'] #=> true, they are equal as values
 *    # ...but...
 *    Measure[1, 'km'].eql? Measure[1.0, 'km'] #=> false, they represent different hash keys
 *
 *  See also Object#eql? for further explanations of the method usage.
 */

#define rb_data_eql rb_struct_eql

/*
 *  call-seq:
 *    hash -> integer
 *
 *  Redefines Object#hash (used to distinguish objects as Hash keys) so that
 *  data objects of the same class with same content would have the same +hash+
 *  value, and represented the same Hash key.
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    Measure[1, 'km'].hash == Measure[1, 'km'].hash #=> true
 *    Measure[1, 'km'].hash == Measure[10, 'km'].hash #=> false
 *    Measure[1, 'km'].hash == Measure[1, 'm'].hash #=> false
 *    Measure[1, 'km'].hash == Measure[1.0, 'km'].hash #=> false
 *
 *    # Structurally similar data class, but shouldn't be considered
 *    # the same hash key
 *    Measurement = Data.define(:amount, :unit)
 *
 *    Measure[1, 'km'].hash == Measurement[1, 'km'].hash #=> false
 */

#define rb_data_hash rb_struct_hash

/*
 *  call-seq:
 *    to_h -> hash
 *    to_h {|name, value| ... } -> hash
 *
 *  Returns Hash representation of the data object.
 *
 *    Measure = Data.define(:amount, :unit)
 *    distance = Measure[10, 'km']
 *
 *    distance.to_h
 *    #=> {amount: 10, unit: "km"}
 *
 *  Like Enumerable#to_h, if the block is provided, it is expected to
 *  produce key-value pairs to construct a hash:
 *
 *
 *    distance.to_h { |name, val| [name.to_s, val.to_s] }
 *    #=> {"amount"=>"10", "unit"=>"km"}
 *
 *  Note that there is a useful symmetry between #to_h and #initialize:
 *
 *   distance2 = Measure.new(**distance.to_h)
 *   #=> #<data Measure amount=10, unit="km">
 *   distance2 == distance
 *   #=> true
 */

#define rb_data_to_h rb_struct_to_h

/*
 *  call-seq:
 *    members -> array_of_symbols
 *
 *  Returns the member names from +self+ as an array:
 *
 *     Measure = Data.define(:amount, :unit)
 *     distance = Measure[10, 'km']
 *
 *     distance.members #=> [:amount, :unit]
 *
 */

#define rb_data_members_m rb_struct_members_m

/*
 *  call-seq:
 *    deconstruct     -> array
 *
 *  Returns the values in +self+ as an array, to use in pattern matching:
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    distance = Measure[10, 'km']
 *    distance.deconstruct #=> [10, "km"]
 *
 *    # usage
 *    case distance
 *    in n, 'km' # calls #deconstruct underneath
 *      puts "It is #{n} kilometers away"
 *    else
 *      puts "Don't know how to handle it"
 *    end
 *    # prints "It is 10 kilometers away"
 *
 *  Or, with checking the class, too:
 *
 *    case distance
 *    in Measure(n, 'km')
 *      puts "It is #{n} kilometers away"
 *    # ...
 *    end
 */

#define rb_data_deconstruct rb_struct_to_a

/*
 *  call-seq:
 *    deconstruct_keys(array_of_names_or_nil) -> hash
 *
 *  Returns a hash of the name/value pairs, to use in pattern matching.
 *
 *    Measure = Data.define(:amount, :unit)
 *
 *    distance = Measure[10, 'km']
 *    distance.deconstruct_keys(nil) #=> {amount: 10, unit: "km"}
 *    distance.deconstruct_keys([:amount]) #=> {amount: 10}
 *
 *    # usage
 *    case distance
 *    in amount:, unit: 'km' # calls #deconstruct_keys underneath
 *      puts "It is #{amount} kilometers away"
 *    else
 *      puts "Don't know how to handle it"
 *    end
 *    # prints "It is 10 kilometers away"
 *
 *  Or, with checking the class, too:
 *
 *    case distance
 *    in Measure(amount:, unit: 'km')
 *      puts "It is #{amount} kilometers away"
 *    # ...
 *    end
 */

static VALUE
rb_data_deconstruct_keys(VALUE s, VALUE keys)
{
    return deconstruct_keys(s, keys, true);
}

/*
 *  Document-class: Struct
 *
 *  :markup: markdown
 *
 *  Class \Struct provides a convenient way to create simple classes.
 *
 *  You can create such a class with method Struct::new.
 *  The new class may be named or anonymous,
 *  and may have members (added setter and getter methods) or be memberless.
 *
 *  ## Working with the Created \Class
 *
 *  ### Instantiating the Created \Class
 *
 *  Like most Ruby classes, the created class has method ::new,
 *  which returns a new instance of the class;
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  point = Point.new(2, 3) # => #<struct Point x=2, y=3>
 *  ```
 *
 *  ### Inherited and Included Methods
 *
 *  The created class:
 *
 *  - Inherits from class \Struct.
 *  - Inherits from [class Object](rdoc-ref:Object@Whats+Here).
 *  - Includes [module Enumerable](rdoc-ref:Enumerable@Whats+Here),
 *    which provides dozens of additional methods.
 *
 *  ### Member-Generated Methods
 *
 *  The created class also has setters and getters specified by its members:
 *
 *  ```
 *  Point = Struct.new(:x, :y)
 *  point = Point.new(2, 3) # => #<struct Point x=2, y=3>
 *  point.respond_to?(:x)   # => true
 *  point.respond_to?(:y)   # => true
 *  point.respond_to?(:x=)  # => true
 *  point.respond_to?(:y=)  # => true
 *  ```
 *
 *  ### Methods for Assigning
 *
 *  - #[]=: Assigns a given value to a given member name.
 *
 *  ### Methods for Fetching
 *
 *  - #[]: Returns the value associated with a given member name.
 *  - #to_a (aliased as #values, #deconstruct): Returns the member values in `self` as an array.
 *  - #deconstruct_keys: Returns a hash of the name/value pairs
 *    for given member names.
 *  - #dig: Returns the object in nested objects that is specified
 *    by a given member name and additional arguments.
 *  - ::members and #members: Returns an array of the member names.
 *  - #select (aliased as #filter): Returns an array of member values from `self`,
 *    as selected by the given block.
 *  - #values_at: Returns an array containing values for given member names.
 *
 *  ### Methods for Comparing
 *
 *  - #==: Returns whether a given object is equal to `self`, using `==`
 *    to compare member values.
 *  - #eql?: Returns whether a given object is equal to `self`,
 *    using `eql?` to compare member values.
 *
 *  ### Methods for Iterating
 *
 *  - #each: Calls a given block with each member name.
 *  - #each_pair: Calls a given block with each member name/value pair.
 *
 *  ### Methods for Converting
 *
 *  - #inspect (aliased as #to_s): Returns a string representation of `self`.
 *  - #to_h: Returns a hash of the member name/value pairs in `self`.
 *
 *  ### Methods for Querying
 *
 *  - #hash: Returns the integer hash code.
 *  - ::keyword_init?: Returns the setting for keyword initialization.
 *  - #size (aliased as #length): Returns the number of members.
 *
 */
void
InitVM_Struct(void)
{
    rb_cStruct = rb_define_class("Struct", rb_cObject);
    rb_include_module(rb_cStruct, rb_mEnumerable);

    rb_undef_alloc_func(rb_cStruct);
    rb_define_singleton_method(rb_cStruct, "new", rb_struct_s_def, -1);
#if 0 /* for RDoc */
    rb_define_singleton_method(rb_cStruct, "keyword_init?", rb_struct_s_keyword_init_p, 0);
    rb_define_singleton_method(rb_cStruct, "members", rb_struct_s_members_m, 0);
#endif

    rb_define_method(rb_cStruct, "initialize", rb_struct_initialize_m, -1);
    rb_define_method(rb_cStruct, "initialize_copy", rb_struct_init_copy, 1);

    rb_define_method(rb_cStruct, "==", rb_struct_equal, 1);
    rb_define_method(rb_cStruct, "eql?", rb_struct_eql, 1);
    rb_define_method(rb_cStruct, "hash", rb_struct_hash, 0);

    rb_define_method(rb_cStruct, "inspect", rb_struct_inspect, 0);
    rb_define_alias(rb_cStruct,  "to_s", "inspect");
    rb_define_method(rb_cStruct, "to_a", rb_struct_to_a, 0);
    rb_define_method(rb_cStruct, "to_h", rb_struct_to_h, 0);
    rb_define_method(rb_cStruct, "values", rb_struct_to_a, 0);
    rb_define_method(rb_cStruct, "size", rb_struct_size, 0);
    rb_define_method(rb_cStruct, "length", rb_struct_size, 0);

    rb_define_method(rb_cStruct, "each", rb_struct_each, 0);
    rb_define_method(rb_cStruct, "each_pair", rb_struct_each_pair, 0);
    rb_define_method(rb_cStruct, "[]", rb_struct_aref, 1);
    rb_define_method(rb_cStruct, "[]=", rb_struct_aset, 2);
    rb_define_method(rb_cStruct, "select", rb_struct_select, -1);
    rb_define_method(rb_cStruct, "filter", rb_struct_select, -1);
    rb_define_method(rb_cStruct, "values_at", rb_struct_values_at, -1);

    rb_define_method(rb_cStruct, "members", rb_struct_members_m, 0);
    rb_define_method(rb_cStruct, "dig", rb_struct_dig, -1);

    rb_define_method(rb_cStruct, "deconstruct", rb_struct_to_a, 0);
    rb_define_method(rb_cStruct, "deconstruct_keys", rb_struct_deconstruct_keys, 1);

    rb_cData = rb_define_class("Data", rb_cObject);

    rb_undef_method(CLASS_OF(rb_cData), "new");
    rb_undef_alloc_func(rb_cData);
    rb_define_singleton_method(rb_cData, "define", rb_data_s_def, -1);

#if 0 /* for RDoc */
    rb_define_singleton_method(rb_cData, "members", rb_data_s_members_m, 0);
#endif

    rb_define_method(rb_cData, "initialize", rb_data_initialize_m, -1);
    rb_define_method(rb_cData, "initialize_copy", rb_data_init_copy, 1);

    rb_define_method(rb_cData, "==", rb_data_equal, 1);
    rb_define_method(rb_cData, "eql?", rb_data_eql, 1);
    rb_define_method(rb_cData, "hash", rb_data_hash, 0);

    rb_define_method(rb_cData, "inspect", rb_data_inspect, 0);
    rb_define_alias(rb_cData,  "to_s", "inspect");
    rb_define_method(rb_cData, "to_h", rb_data_to_h, 0);

    rb_define_method(rb_cData, "members", rb_data_members_m, 0);

    rb_define_method(rb_cData, "deconstruct", rb_data_deconstruct, 0);
    rb_define_method(rb_cData, "deconstruct_keys", rb_data_deconstruct_keys, 1);

    rb_define_method(rb_cData, "with", rb_data_with, -1);
}

#undef rb_intern
void
Init_Struct(void)
{
    InitVM(Struct);
}
