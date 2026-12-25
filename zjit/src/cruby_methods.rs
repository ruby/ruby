/*! This module contains assertions we make about runtime properties of core library methods.
 * Some properties that influence codegen:
 *  - Whether the method has been redefined since boot
 *  - Whether the C method can yield to the GC
 *  - Whether the C method makes any method calls
 *
 * For Ruby methods, many of these properties can be inferred through analyzing the
 * bytecode, but for C methods we resort to annotation and validation in debug builds.
 */

use crate::cruby::*;
use std::collections::HashMap;
use std::ffi::c_void;
use crate::hir_type::{types, Type};
use crate::hir::{self, FieldName};
use crate::vm_frame::EnvField;

// Core library globals and builtin functions
unsafe extern "C" {
    static mut rb_mMath: VALUE;
    fn rb_builtin_ary_at_end(ec: EcPtr, self_: VALUE, index: VALUE) -> VALUE;
    fn rb_builtin_ary_at(ec: EcPtr, self_: VALUE, index: VALUE) -> VALUE;
    fn rb_builtin_ary_first(ec: EcPtr, self_: VALUE) -> VALUE;
    fn rb_builtin_ary_last(ec: EcPtr, self_: VALUE) -> VALUE;
    fn rb_builtin_fixnum_inc(ec: EcPtr, self_: VALUE, num: VALUE) -> VALUE;
    fn rb_builtin_bool_negate(ec: EcPtr, self_: VALUE, value: VALUE) -> VALUE;
}

pub struct Annotations {
    cfuncs: HashMap<*mut c_void, FnProperties>,
    builtin_funcs: HashMap<*mut c_void, FnProperties>,
}

/// Runtime behaviors of C functions that implement a Ruby method
#[derive(Clone, Copy)]
pub struct FnProperties {
    /// Whether it's possible for the function to yield to the GC
    pub no_gc: bool,
    /// Whether it's possible for the function to make a ruby call
    pub leaf: bool,
    /// What Type the C function returns
    pub return_type: Type,
    /// Whether it's legal to remove the call if the result is unused. If the function is also `leaf`
    /// and `no_gc`, it must not stop at a VM barrier (e.g., by taking the VM lock) because we
    /// deduplicate and hoist PatchPoints across the call.
    pub elidable: bool,
    pub inline: fn(&mut hir::Function, hir::BlockId, hir::InsnId, &[hir::InsnId], hir::InsnId) -> Option<hir::InsnId>,
}

/// A safe default for un-annotated Ruby methods: we can't optimize them or their returned values.
impl Default for FnProperties {
    fn default() -> Self {
        Self {
            no_gc: false,
            leaf: false,
            return_type: types::BasicObject,
            elidable: false,
            inline: no_inline,
        }
    }
}

impl Annotations {
    /// Query about properties of a C method
    pub fn get_cfunc_properties(&self, method: *const rb_callable_method_entry_t) -> Option<FnProperties> {
        let fn_ptr = unsafe {
            if VM_METHOD_TYPE_CFUNC != get_cme_def_type(method) {
                return None;
            }
            get_mct_func(get_cme_def_body_cfunc(method.cast()))
        };
        self.cfuncs.get(&fn_ptr).copied()
    }

    /// Query about properties of a builtin function by its pointer
    pub fn get_builtin_properties(&self, bf: *const rb_builtin_function) -> Option<FnProperties> {
        let func_ptr = unsafe { (*bf).func_ptr as *mut c_void };
        self.builtin_funcs.get(&func_ptr).copied()
    }

    pub fn get_builtin_return_type(&self, bf: *const rb_builtin_function) -> Type {
        self.get_builtin_properties(bf).map(|p| p.return_type).unwrap_or(types::BasicObject)
    }
}

fn annotate_c_method(props_map: &mut HashMap<*mut c_void, FnProperties>, class: VALUE, method_name: &'static str, props: FnProperties) {
    // Lookup function pointer of the C method
    let fn_ptr = unsafe {
        // TODO(alan): (side quest) make rust methods and clean up glue code for rb_method_cfunc_t and
        // rb_method_definition_t.
        let method_id = rb_intern2(method_name.as_ptr().cast(), method_name.len() as _);
        let method = rb_method_entry_at(class, method_id);
        assert!(!method.is_null());
        // ME-to-CME cast is fine due to identical layout
        debug_assert_eq!(VM_METHOD_TYPE_CFUNC, get_cme_def_type(method.cast()));
        get_mct_func(get_cme_def_body_cfunc(method.cast()))
    };

    props_map.insert(fn_ptr, props);
}

/// Look up a method and find its builtin function pointer by parsing its ISEQ
/// We currently only support methods with exactly one invokebuiltin instruction
fn annotate_builtin_method(props_map: &mut HashMap<*mut c_void, FnProperties>, class: VALUE, method_name: &'static str, props: FnProperties) {
    unsafe {
        let method_id = rb_intern2(method_name.as_ptr().cast(), method_name.len().try_into().unwrap());
        let method = rb_method_entry_at(class, method_id);
        if method.is_null() {
            panic!("Method {}#{} not found", std::ffi::CStr::from_ptr(rb_class2name(class)).to_str().unwrap_or("?"), method_name);
        }

        // Cast ME to CME - they have identical layout
        let cme = method.cast::<rb_callable_method_entry_t>();
        let def_type = get_cme_def_type(cme);

        if def_type != VM_METHOD_TYPE_ISEQ {
            panic!("Method {}#{} is not an ISEQ method (type: {})",
                std::ffi::CStr::from_ptr(rb_class2name(class)).to_str().unwrap_or("?"),
                method_name, def_type);
        }

        // Get the ISEQ from the method definition
        let iseq = get_def_iseq_ptr((*cme).def);
        if iseq.is_null() {
            panic!("Failed to get ISEQ for {}#{}",
                std::ffi::CStr::from_ptr(rb_class2name(class)).to_str().unwrap_or("?"),
                method_name);
        }

        // Get the size of the ISEQ in instruction units
        let encoded_size = rb_iseq_encoded_size(iseq);

        // Scan through the ISEQ to find invokebuiltin instructions
        let mut insn_idx: u32 = 0;
        let mut func_ptr = std::ptr::null_mut::<c_void>();

        while insn_idx < encoded_size {
            // Get the PC for this instruction index
            let pc = rb_iseq_pc_at_idx(iseq, insn_idx);

            // Get the opcode using the proper decoder
            let opcode = rb_iseq_opcode_at_pc(iseq, pc);

            if opcode == YARVINSN_invokebuiltin as i32 ||
               opcode == YARVINSN_opt_invokebuiltin_delegate as i32 ||
               opcode == YARVINSN_opt_invokebuiltin_delegate_leave as i32 {
                // The first operand is the builtin function pointer
                let bf_value = *pc.add(1);
                let bf_ptr: *const rb_builtin_function = bf_value.as_ptr();

                if func_ptr.is_null() {
                    func_ptr = (*bf_ptr).func_ptr as *mut c_void;
                } else {
                    panic!("Multiple invokebuiltin instructions found in ISEQ for {}#{}",
                        std::ffi::CStr::from_ptr(rb_class2name(class)).to_str().unwrap_or("?"),
                        method_name);
                }
            }

            // Move to the next instruction using the proper length
            insn_idx = insn_idx.saturating_add(rb_insn_len(VALUE(opcode as usize)).try_into().unwrap());
        }

        // Only insert the properties if its iseq has exactly one invokebuiltin instruction
        props_map.insert(func_ptr, props);
    }
}

/// Gather annotations. Run this right after boot since the annotations
/// are about the stock versions of methods.
pub fn init() -> Annotations {
    let cfuncs = &mut HashMap::new();
    let builtin_funcs = &mut HashMap::new();

    macro_rules! annotate {
        ($module:ident, $method_name:literal, $inline:ident) => {
            let mut props = FnProperties::default();
            props.inline = $inline;
            #[allow(unused_unsafe)]
            annotate_c_method(cfuncs, unsafe { $module }, $method_name, props);
        };
        ($module:ident, $method_name:literal, $inline:ident, $return_type:expr $(, $properties:ident)*) => {
            let mut props = FnProperties::default();
            props.return_type = $return_type;
            props.inline = $inline;
            $(
                props.$properties = true;
            )*
            #[allow(unused_unsafe)]
            annotate_c_method(cfuncs, unsafe { $module }, $method_name, props);
        };
        ($module:ident, $method_name:literal, $return_type:expr $(, $properties:ident)*) => {
            let mut props = FnProperties::default();
            props.return_type = $return_type;
            $(
                props.$properties = true;
            )*
            #[allow(unused_unsafe)]
            annotate_c_method(cfuncs, unsafe { $module }, $method_name, props);
        }
    }

    macro_rules! annotate_builtin {
        ($module:ident, $method_name:literal, $return_type:expr) => {
            annotate_builtin!($module, $method_name, $return_type, no_gc, leaf, elidable)
        };
        ($module:ident, $method_name:literal, $return_type:expr $(, $properties:ident)*) => {
            let mut props = FnProperties::default();
            props.return_type = $return_type;
            $(props.$properties = true;)+
            annotate_builtin_method(builtin_funcs, unsafe { $module }, $method_name, props);
        };
        ($module:ident, $method_name:literal, $inline:ident, $return_type:expr $(, $properties:ident)*) => {
            let mut props = FnProperties::default();
            props.return_type = $return_type;
            props.inline = $inline;
            $(props.$properties = true;)+
            annotate_builtin_method(builtin_funcs, unsafe { $module }, $method_name, props);
        };
        ($func:ident, $inline:ident) => {
            annotate_builtin!($func, $inline, types::BasicObject)
        };
        ($func:ident, $inline:ident, $return_type:expr) => {
            builtin_funcs.insert($func as *mut c_void, FnProperties {
                inline: $inline,
                return_type: $return_type,
                ..Default::default()
            });
        }
    }

    annotate!(rb_mKernel, "itself", inline_kernel_itself);
    annotate!(rb_mKernel, "block_given?", inline_kernel_block_given_p);
    annotate!(rb_mKernel, "===", inline_eqq);
    annotate!(rb_mKernel, "is_a?", inline_kernel_is_a_p);
    annotate!(rb_cString, "bytesize", inline_string_bytesize);
    annotate!(rb_cString, "size", types::Fixnum, no_gc, leaf, elidable);
    annotate!(rb_cString, "length", types::Fixnum, no_gc, leaf, elidable);
    annotate!(rb_cString, "getbyte", inline_string_getbyte);
    annotate!(rb_cString, "byteslice", inline_string_byteslice);
    annotate!(rb_cString, "setbyte", inline_string_setbyte);
    annotate!(rb_cString, "empty?", inline_string_empty_p, types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cString, "<<", inline_string_append);
    annotate!(rb_cString, "==", inline_string_eq);
    annotate!(rb_cString, "%", types::StringExact);
    annotate!(rb_cIOBuffer, "get_value", inline_io_buffer_get_value, types::Integer.union(types::Float));
    // Not elidable; has a side effect of setting the encoding if ENC_CODERANGE_UNKNOWN.
    annotate!(rb_cModule, "name", types::String.union(types::NilClass), no_gc, leaf, elidable);
    annotate!(rb_cModule, "===", inline_module_eqq, types::BoolExact, no_gc, leaf);
    annotate!(rb_cArray, "length", inline_array_length, types::Fixnum, no_gc, leaf, elidable);
    annotate!(rb_cArray, "empty?", inline_array_empty_p, types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cArray, "reverse", types::ArrayExact, leaf, elidable);
    annotate!(rb_cArray, "join", types::StringExact);
    annotate!(rb_cArray, "[]", inline_array_aref);
    annotate!(rb_cArray, "[]=", inline_array_aset);
    annotate!(rb_cArray, "<<", inline_array_push);
    annotate!(rb_cArray, "push", inline_array_push);
    annotate!(rb_cArray, "pop", inline_array_pop);
    annotate!(rb_cArray, "==", inline_array_eq);
    annotate!(rb_cHash, "[]", inline_hash_aref);
    annotate!(rb_cHash, "[]=", inline_hash_aset);
    annotate!(rb_cHash, "size", types::Fixnum, no_gc, leaf, elidable);
    annotate!(rb_cHash, "empty?", types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cNilClass, "nil?", inline_nilclass_nil_p);
    annotate!(rb_cNilClass, "to_s", inline_nilclass_to_s);
    annotate!(rb_mKernel, "nil?", inline_kernel_nil_p);
    annotate!(rb_mKernel, "respond_to?", inline_kernel_respond_to_p);
    annotate!(rb_mKernel, "dup", inline_kernel_dup);
    annotate!(rb_mKernel, "hash", types::Fixnum);
    annotate!(rb_cBasicObject, "==", inline_basic_object_eq, types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cBasicObject, "!", inline_basic_object_not, types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cBasicObject, "initialize", inline_basic_object_initialize);
    annotate!(rb_cStruct, "initialize", inline_struct_initialize);
    annotate!(rb_cClass, "allocate", inline_class_allocate);
    annotate!(rb_cClass, "superclass", inline_class_superclass, types::Class.union(types::NilClass));
    annotate!(rb_cInteger, "succ", inline_integer_succ);
    annotate!(rb_cInteger, "pred", inline_integer_pred);
    annotate!(rb_cInteger, "^", inline_integer_xor);
    annotate!(rb_cInteger, "==", inline_integer_eq);
    annotate!(rb_cInteger, "+", inline_integer_plus);
    annotate!(rb_cInteger, "-", inline_integer_minus);
    annotate!(rb_cInteger, "*", inline_integer_mult);
    annotate!(rb_cInteger, "/", inline_integer_div);
    annotate!(rb_cInteger, "%", inline_integer_mod);
    annotate!(rb_cInteger, "&", inline_integer_and);
    annotate!(rb_cInteger, "|", inline_integer_or);
    annotate!(rb_cInteger, "anybits?", inline_integer_anybits_p);
    annotate!(rb_cInteger, ">", inline_integer_gt);
    annotate!(rb_cInteger, ">=", inline_integer_ge);
    annotate!(rb_cInteger, "<", inline_integer_lt);
    annotate!(rb_cInteger, "<=", inline_integer_le);
    annotate!(rb_cInteger, "<<", inline_integer_lshift);
    annotate!(rb_cInteger, ">>", inline_integer_rshift);
    annotate!(rb_cInteger, "[]", inline_integer_aref);
    annotate!(rb_cInteger, "to_s", types::StringExact);
    annotate!(rb_cInteger, "to_f", inline_integer_to_f, types::Float);
    annotate!(rb_cRegexp, "to_s", types::StringExact);
    annotate!(rb_cFloat, "+", inline_float_plus);
    annotate!(rb_cFloat, "-", inline_float_minus);
    annotate!(rb_cFloat, "*", inline_float_mul);
    annotate!(rb_cFloat, "/", inline_float_div);
    annotate!(rb_cFloat, "**", inline_float_pow);
    annotate!(rb_cFloat, "to_i", inline_float_to_i);
    annotate!(rb_cFloat, "to_int", inline_float_to_i);
    annotate!(rb_cFloat, "==", inline_float_eq);
    annotate!(rb_cFloat, ">", inline_float_gt);
    annotate!(rb_cFloat, ">=", inline_float_ge);
    annotate!(rb_cFloat, "<", inline_float_lt);
    annotate!(rb_cFloat, "<=", inline_float_le);
    let math_singleton = unsafe { rb_singleton_class(rb_mMath) };
    annotate!(math_singleton, "sqrt", inline_math_sqrt, types::Float);
    annotate!(math_singleton, "sin", inline_math_sin, types::Float);
    annotate!(math_singleton, "cos", inline_math_cos, types::Float);
    annotate!(rb_cString, "to_s", inline_string_to_s, types::StringExact);
    annotate!(rb_cString, "to_sym", inline_string_to_sym, types::Symbol);
    annotate!(rb_cString, "freeze", inline_freeze);
    annotate!(rb_cString, "-@", inline_string_uminus);
    annotate!(rb_cArray, "freeze", inline_freeze);
    annotate!(rb_cHash, "freeze", inline_freeze);
    annotate!(rb_cFloat, "nan?", types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cFloat, "finite?", types::BoolExact, no_gc, leaf, elidable);
    annotate!(rb_cFloat, "infinite?", types::Fixnum.union(types::NilClass), no_gc, leaf, elidable);
    annotate!(rb_cFalseClass, "&", inline_falseclass_and);
    annotate!(rb_cFalseClass, "to_s", inline_falseclass_to_s);
    annotate!(rb_cTrueClass, "&", inline_trueclass_and);
    annotate!(rb_cTrueClass, "to_s", inline_trueclass_to_s);
    let thread_singleton = unsafe { rb_singleton_class(rb_cThread) };
    annotate!(thread_singleton, "current", inline_thread_current, types::BasicObject, no_gc, leaf);

    annotate_builtin!(rb_cInteger, "zero?", types::BoolExact);
    annotate_builtin!(rb_cInteger, "even?", types::BoolExact);
    annotate_builtin!(rb_cInteger, "odd?", types::BoolExact);
    annotate_builtin!(rb_cFloat, "-@", inline_float_uminus, types::Float, leaf, elidable);
    annotate_builtin!(rb_cFloat, "abs", inline_float_abs, types::Float, leaf, elidable);
    annotate_builtin!(rb_cFloat, "zero?", inline_float_zero_p, types::BoolExact, no_gc, leaf, elidable);
    annotate_builtin!(rb_cFloat, "positive?", inline_float_positive_p, types::BoolExact, no_gc, leaf, elidable);
    annotate_builtin!(rb_cFloat, "negative?", inline_float_negative_p, types::BoolExact, no_gc, leaf, elidable);
    annotate_builtin!(rb_mKernel, "Float", types::Float.union(types::NilClass));
    annotate_builtin!(rb_mKernel, "Integer", types::Integer.union(types::NilClass));
    annotate_builtin!(rb_mKernel, "class", inline_kernel_class, types::Class, leaf);
    annotate_builtin!(rb_mKernel, "frozen?", types::BoolExact);
    annotate_builtin!(rb_cSymbol, "name", types::StringExact);
    annotate_builtin!(rb_cSymbol, "to_s", types::StringExact);
    annotate_builtin!(rb_cString, "ascii_only?", inline_string_ascii_only_p, types::BoolExact, no_gc, leaf);
    annotate_builtin!(rb_cString, "valid_encoding?", inline_string_valid_encoding_p, types::BoolExact, no_gc, leaf);
    annotate_builtin!(rb_cSymbol, "empty?", types::BoolExact);

    annotate_builtin!(rb_builtin_bool_negate, inline_bool_negate, types::BoolExact);

    // Array iteration builtins (used in with_jit Array#each, map, select, find)
    annotate_builtin!(rb_builtin_fixnum_inc, inline_fixnum_inc, types::Fixnum);
    annotate_builtin!(rb_builtin_ary_at, inline_ary_at);
    annotate_builtin!(rb_builtin_ary_at_end, inline_ary_at_end, types::BoolExact);
    annotate_builtin!(rb_builtin_ary_first, inline_ary_first);
    annotate_builtin!(rb_builtin_ary_last, inline_ary_last);

    Annotations {
        cfuncs: std::mem::take(cfuncs),
        builtin_funcs: std::mem::take(builtin_funcs),
    }
}

fn no_inline(_fun: &mut hir::Function, _block: hir::BlockId, _recv: hir::InsnId, _args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    None
}

fn inline_string_to_s(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if args.is_empty() && fun.likely_a(recv, types::StringExact, state) {
        let recv = fun.coerce_to(block, recv, types::StringExact, state);
        return Some(recv);
    }
    None
}

fn inline_string_to_sym(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    debug_assert!(args.is_empty());
    if fun.likely_a(recv, types::String, state) {
        let recv = fun.coerce_to(block, recv, types::String, state);
        return Some(fun.push_insn(block, hir::Insn::StringIntern { val: recv, state }));
    }
    None
}

/// Inline `String#freeze`, `Array#freeze`, and `Hash#freeze` on an object that is already frozen,
/// in which case they return the receiver. See `rb_str_freeze` (string.c), `rb_ary_freeze`
/// (array.c), and `rb_hash_freeze` (hash.c).
fn inline_freeze(fun: &mut hir::Function, _block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    let obj = fun.type_of(recv).ruby_object()?;
    if obj.is_frozen() {
        return Some(recv);
    }
    None
}

/// Inline `String#-@` on a string that is already deduplicated (an fstring).
///
/// This mirrors `str_uminus` and `rb_fstring` in string.c. `str_uminus` calls `rb_fstring`, which
/// returns the receiver right away if it has `RSTRING_FSTR` set. Otherwise, for a bare `String`
/// (no ivars, class exactly `String`), it looks up or registers the string in the fstring table
/// and returns the interned copy, which is a different object even when the receiver is already
/// frozen. So "frozen" is not enough to fold `-str` to `str`; we need `RSTRING_FSTR`.
///
/// `rb_fstring` also returns the receiver in some cases that are not handled here, such as a
/// frozen non-bare embedded string. Those are rare, and fall back to calling the method.
fn inline_string_uminus(fun: &mut hir::Function, _block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    let obj = fun.type_of(recv).ruby_object()?;
    debug_assert!(obj.string_p());
    if obj.builtin_flags() & RSTRING_FSTR as usize != 0 {
        return Some(recv);
    }
    None
}

fn inline_falseclass_and(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    // FalseClass#& just returns Qfalse and ignores its argument.
    let &[_] = args else { return None; };
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }))
}

fn inline_falseclass_to_s(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    // Just returns static constant rb_cFalseClass_to_s
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(unsafe { rb_false_to_s(Qfalse) }) }))
}

fn inline_trueclass_and(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    // TrueClass#& does RBOOL(RTEST(arg))
    let &[val] = args else { return None; };
    let test = fun.push_insn(block, hir::Insn::Test { val });
    Some(fun.push_insn(block, hir::Insn::BoxBool { val: test }))
}

fn inline_trueclass_to_s(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    // Just returns static constant rb_cTrueClass_to_s
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(unsafe { rb_true_to_s(Qtrue) }) }))
}

fn inline_thread_current(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    let ec = fun.push_insn(block, hir::Insn::LoadEC);
    let thread_ptr = fun.load_field(block, ec, FieldName::thread_ptr, RUBY_OFFSET_EC_THREAD_PTR, types::CPtr);
    // TODO(max): Add Thread type. But Thread.current is not guaranteed to be an exact Thread.
    // You can make subclasses...
    let thread_self = fun.load_field(block, thread_ptr, FieldName::SelfParam, RUBY_OFFSET_THREAD_SELF, types::BasicObject);
    Some(thread_self)
}

fn inline_kernel_itself(_fun: &mut hir::Function, _block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    if args.is_empty() {
        // No need to coerce the receiver; that is done by the Send rewriting.
        return Some(recv);
    }
    None
}

fn inline_kernel_block_given_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };

    // Use the FrameState's iseq rather than fun.iseq(). For inlined code these diverge:
    // fun.iseq() is the outer JIT function, while state.iseq is the iseq of the frame that
    // will be live when this block_given? actually runs. The level computed from fun.iseq()
    // walks the wrong number of EP links at runtime (crashes when the outer is a block iseq
    // and the callee is a method, because the walk overshoots the inlined method's frame).
    let call_site_iseq = fun.frame_state(state).iseq;
    let local_iseq = unsafe { rb_get_iseq_body_local_iseq(call_site_iseq) };
    if unsafe { rb_get_iseq_body_type(local_iseq) } == ISEQ_TYPE_METHOD {
        // Get the EP of the ISeq of the containing method, or "local level", skipping over block-level EPs.
        // Equivalent of GET_LEP() macro.
        let level = crate::cruby::get_lvar_level(call_site_iseq);
        let lep = fun.push_insn(block, hir::Insn::GetEP { level });
        let block_handler = fun.load_ep_env_field(block, lep, EnvField::Specval, types::RubyValue);
        Some(fun.push_insn(block, hir::Insn::IsBlockGiven { block_handler }))
    } else {
        Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }))
    }
}

fn inline_array_aref(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if let &[index] = args {
        if fun.likely_a(recv, types::Array, state)
            && fun.likely_a(index, types::Fixnum, state)
        {
            let recv = fun.coerce_to(block, recv, types::Array, state);
            let index = fun.coerce_to(block, index, types::Fixnum, state);
            let index = fun.push_insn(block, hir::Insn::UnboxFixnum { val: index });
            let length = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
            let index = fun.push_insn(block, hir::Insn::AdjustBounds { index, length });
            let result = fun.push_insn(block, hir::Insn::ArrayArefChecked { array: recv, index, length });
            return Some(result);
        }
    }
    None
}

fn inline_array_aset(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if let &[index, val] = args {
        if fun.likely_a(recv, types::ArrayExact, state)
            && fun.likely_a(index, types::Fixnum, state)
        {
            let recv = fun.coerce_to(block, recv, types::ArrayExact, state);
            let index = fun.coerce_to(block, index, types::Fixnum, state);
            // rb_ary_aset checks for a frozen receiver before it checks the index, but
            // rb_ary_store checks the index first. Let the interpreter handle frozen
            // receivers so the original call instruction determines which error is raised.
            fun.guard_not_frozen(block, recv, state);

            // rb_ary_store handles negative and out-of-bounds indices and the write barrier.
            let index = fun.push_insn(block, hir::Insn::UnboxFixnum { val: index });
            fun.push_insn(block, hir::Insn::ArrayStore { array: recv, index, val, state });
            return Some(val);
        }
    }
    None
}

fn inline_array_push(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    // Inline only the case of `<<` or `push` when called with a single argument.
    if let &[val] = args {
        if !fun.likely_a(recv, types::Array, state) { return None; }
        let recv = fun.coerce_to(block, recv, types::Array, state);
        fun.guard_not_frozen(block, recv, state);
        let _ = fun.push_insn(block, hir::Insn::ArrayPush { array: recv, val, state });
        return Some(recv);
    }
    None
}

fn inline_array_pop(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    // Only inline the case of no arguments.
    let &[] = args else { return None; };
    if !fun.likely_a(recv, types::Array, state) { return None; }
    let recv = fun.coerce_to(block, recv, types::Array, state);
    fun.guard_not_frozen(block, recv, state);
    fun.guard_not_shared(block, recv, state);
    Some(fun.push_insn(block, hir::Insn::ArrayPop { array: recv, state }))
}

fn inline_array_eq(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    // Heuristic: Objects get compared to nil a lot, so we can optimize that case:
    // * `Array#==` (`rb_ary_equal`) checks if the other object is not `Array` but responds to
    //   `to_ary`, and, if neither, returns `Qfalse`
    if fun.is_a(other, types::NilClass)
        && fun.assume_method_not_defined(block, unsafe { rb_cNilClass }, ID!(to_ary), state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    None
}

fn inline_hash_aref(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[key] = args else { return None; };

    // Only optimize exact Hash, not subclasses
    if fun.likely_a(recv, types::HashExact, state) {
        let recv = fun.coerce_to(block, recv, types::HashExact, state);
        let result = fun.push_insn(block, hir::Insn::HashAref { hash: recv, key, state });
        Some(result)
    } else {
        None
    }
}

fn inline_hash_aset(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[key, val] = args else { return None; };

    // Only optimize exact Hash, not subclasses
    if fun.likely_a(recv, types::HashExact, state) {
        let recv = fun.coerce_to(block, recv, types::HashExact, state);
        let _ = fun.push_insn(block, hir::Insn::HashAset { hash: recv, key, val, state });
        // Hash#[]= returns the value, not the hash
        Some(val)
    } else {
        None
    }
}

fn inline_string_bytesize(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if args.is_empty() && fun.likely_a(recv, types::String, state) {
        let recv = fun.coerce_to(block, recv, types::String, state);
        let len = fun.load_string_length(block, recv);

        let result = fun.push_insn(block, hir::Insn::BoxFixnum {
            val: len,
            state,
        });

        return Some(result);
    }
    None
}

fn inline_string_getbyte(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[index] = args else { return None; };
    if fun.likely_a(index, types::Fixnum, state) {
        // String#getbyte with a Fixnum is leaf and nogc; otherwise it may run arbitrary Ruby code
        // when converting the index to a C integer.
        let index = fun.coerce_to(block, index, types::Fixnum, state);
        let unboxed_index = fun.push_insn(block, hir::Insn::UnboxFixnum { val: index });
        let len = fun.load_string_length(block, recv);
        // TODO(max): Find a way to mark these guards as not needed for correctness... as in, once
        // the data dependency is gone (say, the StringGetbyte is elided), they can also be elided.
        //
        // This is unlike most other guards.
        let unboxed_index = fun.push_insn(block, hir::Insn::GuardLess { left: unboxed_index, right: len, reason: Box::new(SideExitReason::GuardLess), state });
        let unboxed_index = fun.push_insn(block, hir::Insn::AdjustBounds { index: unboxed_index, length: len });
        let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
        use crate::hir::SideExitReason;
        let _ = fun.push_insn(block, hir::Insn::GuardGreaterEq { left: unboxed_index, right: zero, reason: Box::new(SideExitReason::GuardGreaterEq), state });
        let result = fun.push_insn(block, hir::Insn::StringGetbyte { string: recv, index: unboxed_index });
        return Some(result);
    }
    None
}

/// The IO::Buffer data types ZJIT loads inline.
///
/// TODO(himura467): add the signed types, which need sign-extending loads.
/// TODO(himura467): add the 64-bit types, whose values do not always fit in a
/// Fixnum.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum IOBufferValueType {
    U8,
    U16Le,
    U16Be,
    U32Le,
    U32Be,
}

impl IOBufferValueType {
    /// Map an IO::Buffer data type symbol to the load it becomes, or None for the
    /// types that still go through the C function
    fn from_symbol(symbol: VALUE) -> Option<Self> {
        if !symbol.static_sym_p() { return None; }
        let id = unsafe { rb_sym2id(symbol) };
        if id == ID!(U8) { Some(Self::U8) }
        else if id == ID!(u16) { Some(Self::U16Le) }
        else if id == ID!(U16) { Some(Self::U16Be) }
        else if id == ID!(u32) { Some(Self::U32Le) }
        else if id == ID!(U32) { Some(Self::U32Be) }
        else { None }
    }

    /// Width of the load, in bytes
    fn num_bytes(self) -> usize {
        match self {
            Self::U8 => 1,
            Self::U16Le | Self::U16Be => 2,
            Self::U32Le | Self::U32Be => 4,
        }
    }

    fn byteswap(self) -> bool {
        matches!(self, Self::U16Be | Self::U32Be)
    }
}

fn inline_io_buffer_get_value(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    use crate::hir::SideExitReason;
    let &[buffer_type, offset] = args else { return None; };
    let value_type = IOBufferValueType::from_symbol(fun.type_of(buffer_type).ruby_object()?)?;
    if !fun.likely_a(offset, types::Fixnum, state) { return None; }
    let num_bytes = value_type.num_bytes();
    let offset = fun.coerce_to(block, offset, types::Fixnum, state);
    let offset = fun.push_insn(block, hir::Insn::UnboxFixnum { val: offset });
    let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
    let offset = fun.push_insn(block, hir::Insn::GuardGreaterEq { left: offset, right: zero, reason: Box::new(SideExitReason::GuardGreaterEq), state });
    let length = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CUInt64(num_bytes as u64) });
    let ptr = fun.push_insn(block, hir::Insn::CCall {
        cfunc: rb_jit_io_buffer_readable_ptr as *const u8,
        recv,
        args: vec![offset, length],
        name: ID!(rb_jit_io_buffer_readable_ptr),
        owner: Qnil,
        return_type: types::CPtr,
        elidable: true,
    });
    let ptr = fun.push_insn(block, hir::Insn::GuardNotNull { val: ptr, reason: Box::new(SideExitReason::GuardIOBufferReadable), state });
    Some(fun.push_insn(block, hir::Insn::LoadFixnum { ptr, num_bytes, byteswap: value_type.byteswap() }))
}

fn inline_string_byteslice(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[beg, len] = args else { return None; };
    if fun.likely_a(beg, types::Fixnum, state) && fun.likely_a(len, types::Fixnum, state) {
        let beg = fun.coerce_to(block, beg, types::Fixnum, state);
        let len = fun.coerce_to(block, len, types::Fixnum, state);
        Some(fun.push_insn(block, hir::Insn::StringByteslice { string: recv, beg, len, state }))
    } else {
        None
    }
}

fn inline_string_setbyte(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[index, value] = args else { return None; };
    if fun.likely_a(index, types::Fixnum, state) && fun.likely_a(value, types::Fixnum, state) {
        let index = fun.coerce_to(block, index, types::Fixnum, state);
        let value = fun.coerce_to(block, value, types::Fixnum, state);

        let unboxed_index = fun.push_insn(block, hir::Insn::UnboxFixnum { val: index });
        let len = fun.load_string_length(block, recv);
        let unboxed_index = fun.push_insn(block, hir::Insn::GuardLess { left: unboxed_index, right: len, reason: Box::new(SideExitReason::GuardLess), state });
        let unboxed_index = fun.push_insn(block, hir::Insn::AdjustBounds { index: unboxed_index, length: len });
        let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
        use crate::hir::SideExitReason;
        let _ = fun.push_insn(block, hir::Insn::GuardGreaterEq { left: unboxed_index, right: zero, reason: Box::new(SideExitReason::GuardGreaterEq), state });
        // We know that all String are HeapObject, so no need to insert a GuardType(HeapObject).
        fun.guard_str_independent(block, recv, state);
        let _ = fun.push_insn(block, hir::Insn::StringSetbyteFixnum { string: recv, index, value });
        // String#setbyte returns the fixnum provided as its `value` argument back to the caller.
        Some(value)
    } else {
        None
    }
}

fn inline_string_empty_p(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    let len = fun.load_string_length(block, recv);
    let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
    let is_zero = fun.push_insn(block, hir::Insn::IsBitEqual { left: len, right: zero });
    let result = fun.push_insn(block, hir::Insn::BoxBool { val: is_zero });
    Some(result)
}

fn string_coderange(fun: &mut hir::Function, block: hir::BlockId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    if !fun.likely_a(recv, types::String, state) { return None; }
    let recv = fun.coerce_to(block, recv, types::String, state);
    let flags = fun.load_rbasic_flags(block, recv);
    let mask = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CUInt64(RUBY_ENC_CODERANGE_MASK.into()) });
    let cr = fun.push_insn(block, hir::Insn::IntAnd { left: flags, right: mask });
    Some(fun.push_insn(block, hir::Insn::StringCoderange { string: recv, cached: cr }))
}

// Inlines String#ascii_only? (rb_str_is_ascii_only_p): coderange == 7BIT.
fn inline_string_ascii_only_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let cr = string_coderange(fun, block, args, state)?;
    let seven_bit = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(RUBY_ENC_CODERANGE_7BIT.into()) });
    let is_7bit = fun.push_insn(block, hir::Insn::IsBitEqual { left: cr, right: seven_bit });
    Some(fun.push_insn(block, hir::Insn::BoxBool { val: is_7bit }))
}

// Inlines String#valid_encoding? (rb_str_valid_encoding_p): coderange != BROKEN.
fn inline_string_valid_encoding_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let cr = string_coderange(fun, block, args, state)?;
    let broken = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(RUBY_ENC_CODERANGE_BROKEN.into()) });
    let is_valid = fun.push_insn(block, hir::Insn::IsBitNotEqual { left: cr, right: broken });
    Some(fun.push_insn(block, hir::Insn::BoxBool { val: is_valid }))
}

fn inline_string_append(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    // Inline only StringExact << String, which matches original type check from
    // `vm_opt_ltlt`, which checks `RB_TYPE_P(obj, T_STRING)`.
    if fun.likely_a(recv, types::StringExact, state) && fun.likely_a(other, types::String, state) {
        let recv = fun.coerce_to(block, recv, types::StringExact, state);
        let other = fun.coerce_to(block, other, types::String, state);
        let _ = fun.push_insn(block, hir::Insn::StringAppend { recv, other, state });
        return Some(recv);
    }
    if fun.likely_a(recv, types::StringExact, state) && fun.likely_a(other, types::Fixnum, state) {
        let recv = fun.coerce_to(block, recv, types::StringExact, state);
        let other = fun.coerce_to(block, other, types::Fixnum, state);
        let _ = fun.push_insn(block, hir::Insn::StringAppendCodepoint { recv, other, state });
        return Some(recv);
    }
    None
}

fn inline_string_eq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if fun.likely_a(recv, types::String, state) && fun.likely_a(other, types::String, state) {
        let recv = fun.coerce_to(block, recv, types::String, state);
        let other = fun.coerce_to(block, other, types::String, state);
        let result = fun.push_insn(block, hir::Insn::StringEqual { left: recv, right: other });
        return Some(result);
    }
    // Heuristic: Objects get compared to nil a lot, so we can optimize that case:
    // * `String#==` (`rb_str_equal`) checks if the other object is not `String` but responds to
    //   `to_str`, and, if neither, returns `Qfalse`
    if fun.is_a(other, types::NilClass)
        && fun.assume_method_not_defined(block, unsafe { rb_cNilClass }, ID!(to_str), state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    None
}

fn inline_module_eqq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if fun.is_a(recv, types::Class) {
        let result = fun.push_insn(block, hir::Insn::IsA { val: other, class: recv });
        return Some(result);
    }
    None
}

fn inline_array_length(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    if fun.likely_a(recv, types::Array, state) {
        let recv = fun.coerce_to(block, recv, types::Array, state);
        let length_cint = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
        let result = fun.push_insn(block, hir::Insn::BoxFixnum { val: length_cint, state });
        return Some(result);
    }
    None
}

fn inline_array_empty_p(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    if fun.likely_a(recv, types::Array, state) {
        let recv = fun.coerce_to(block, recv, types::Array, state);
        let length_cint = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
        let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
        let result_c = fun.push_insn(block, hir::Insn::IsBitEqual { left: length_cint, right: zero });
        let result = fun.push_insn(block, hir::Insn::BoxBool { val: result_c });
        return Some(result);
    }
    None
}

fn inline_integer_succ(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    if fun.likely_a(recv, types::Fixnum, state) {
        let left = fun.coerce_to(block, recv, types::Fixnum, state);
        let right = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(VALUE::fixnum_from_usize(1)) });
        let result = fun.push_insn(block, hir::Insn::FixnumAdd { left, right, state });
        return Some(result);
    }
    None
}

fn inline_integer_pred(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    if fun.likely_a(recv, types::Fixnum, state) {
        let left = fun.coerce_to(block, recv, types::Fixnum, state);
        let right = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(VALUE::fixnum_from_usize(1)) });
        let result = fun.push_insn(block, hir::Insn::FixnumSub { left, right, state });
        return Some(result);
    }
    None
}

fn inline_integer_xor(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[right] = args else { return None; };
    if fun.likely_a(recv, types::Fixnum, state) && fun.likely_a(right, types::Fixnum, state) {
        let left = fun.coerce_to(block, recv, types::Fixnum, state);
        let right = fun.coerce_to(block, right, types::Fixnum, state);
        let result = fun.push_insn(block, hir::Insn::FixnumXor { left, right });
        return Some(result);
    }
    None
}

fn basic_op_unredefined(bop: u32, redefined_flag: u32) -> bool {
    unsafe { rb_BASIC_OP_UNREDEFINED_P(bop, redefined_flag) }
}

fn box_f64_result(fun: &mut hir::Function, block: hir::BlockId, val: hir::InsnId, state: hir::InsnId) -> hir::InsnId {
    fun.push_insn(block, hir::Insn::BoxFloat { val, state })
}

fn can_float_compare_operand(fun: &hir::Function, val: hir::InsnId, state: hir::InsnId) -> bool {
    matches!(fun.find_ref(val), hir::Insn::BoxFloat { .. })
        || fun.type_of(val).is_cdouble()
        || fun.likely_a(val, types::Flonum, state)
        || fun.likely_a(val, types::Float, state)
}

fn can_float_op_operand(fun: &hir::Function, val: hir::InsnId, is_recv: bool, state: hir::InsnId) -> bool {
    can_float_compare_operand(fun, val, state)
        || (!is_recv && fun.likely_a(val, types::Fixnum, state))
}

fn float_op_operand_f64(fun: &mut hir::Function, block: hir::BlockId, val: hir::InsnId, is_recv: bool, state: hir::InsnId) -> Option<hir::InsnId> {
    if fun.type_of(val).is_cdouble() {
        return Some(val);
    }
    if let &hir::Insn::BoxFloat { val: f64_val, .. } = fun.find_ref(val) {
        return Some(f64_val);
    }
    if !fun.has_mixed_float_profile(val, state) && fun.likely_a(val, types::Flonum, state) {
        let val = coerce_float_op_operand(fun, block, val, types::Flonum, state);
        return Some(fun.push_insn(block, hir::Insn::UnboxFloat { val }));
    }
    if !is_recv && fun.likely_a(val, types::Fixnum, state) {
        let val = coerce_float_op_operand(fun, block, val, types::Fixnum, state);
        return Some(fun.push_insn(block, hir::Insn::FixnumToF64 { val }));
    }
    if fun.likely_a(val, types::Float, state) {
        let val = coerce_float_op_operand(fun, block, val, types::Float, state);
        return Some(fun.push_insn(block, hir::Insn::UnboxRubyFloat { val }));
    }
    None
}

fn try_inline_float_op(fun: &mut hir::Function, block: hir::BlockId, op: hir::F64BinOp, bop: u32, recv: hir::InsnId, other: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !basic_op_unredefined(bop, FLOAT_REDEFINED_OP_FLAG) {
        return None;
    }
    if can_float_op_operand(fun, recv, true, state) && can_float_op_operand(fun, other, false, state) {
        let recv = float_op_operand_f64(fun, block, recv, true, state)?;
        let other = float_op_operand_f64(fun, block, other, false, state)?;
        let result = fun.push_insn(block, hir::Insn::F64BinOp { op, left: recv, right: other });
        return Some(box_f64_result(fun, block, result, state));
    }
    None
}

fn coerce_float_op_operand(fun: &mut hir::Function, block: hir::BlockId, val: hir::InsnId, guard_type: Type, state: hir::InsnId) -> hir::InsnId {
    if fun.is_a(val, guard_type) {
        val
    } else {
        fun.guard_type_recompile(block, val, guard_type, state, hir::Recompile)
    }
}

fn inline_float_plus(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_op(fun, block, hir::F64BinOp::Add, BOP_PLUS, recv, other, state)
}

fn inline_float_minus(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_op(fun, block, hir::F64BinOp::Sub, BOP_MINUS, recv, other, state)
}

fn inline_float_mul(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_op(fun, block, hir::F64BinOp::Mul, BOP_MULT, recv, other, state)
}

fn inline_float_div(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_op(fun, block, hir::F64BinOp::Div, BOP_DIV, recv, other, state)
}

fn inline_float_uminus(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    let res = fun.push_insn(block, hir::Insn::F64UnaryOp { op: hir::F64UnaryOp::Neg, val });
    Some(box_f64_result(fun, block, res, state))
}

fn inline_float_abs(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    let res = fun.push_insn(block, hir::Insn::F64UnaryOp { op: hir::F64UnaryOp::Abs, val });
    Some(box_f64_result(fun, block, res, state))
}

fn inline_integer_to_f(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    if fun.likely_a(recv, types::Fixnum, state) {
        let recv = fun.coerce_to(block, recv, types::Fixnum, state);
        let f64_val = fun.push_insn(block, hir::Insn::FixnumToF64 { val: recv });
        return Some(box_f64_result(fun, block, f64_val, state));
    }
    None
}

fn constant_f64_value(fun: &hir::Function, val: hir::InsnId) -> Option<f64> {
    if let Some(d) = fun.type_of(val).cdouble_value() {
        return Some(d);
    }
    if let Some(n) = fun.type_of(val).fixnum_value() {
        return Some(n as f64);
    }
    fun.type_of(val).ruby_object().filter(|v| v.flonum_p()).map(|v| v.as_flonum_f64())
}

fn inline_float_pow(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if !can_float_op_operand(fun, recv, true, state) || !can_float_op_operand(fun, other, false, state) {
        return None;
    }

    // Fast specializations for common constant exponents (valid for all floats):
    if let Some(exp) = constant_f64_value(fun, other) {
        if exp == 2.0 {
            let x = float_op_operand_f64(fun, block, recv, true, state)?;
            let res = fun.push_insn(block, hir::Insn::F64BinOp { op: hir::F64BinOp::Mul, left: x, right: x });
            return Some(box_f64_result(fun, block, res, state));
        }
        if exp == -1.0 {
            let x = float_op_operand_f64(fun, block, recv, true, state)?;
            let one = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CDouble(1.0) });
            let res = fun.push_insn(block, hir::Insn::F64BinOp { op: hir::F64BinOp::Div, left: one, right: x });
            return Some(box_f64_result(fun, block, res, state));
        }
        if exp == 0.5 || exp == -0.5 {
            let x = float_op_operand_f64(fun, block, recv, true, state)?;
            if !is_nonnegative_f64(fun, x, 0) {
                fun.push_insn(block, hir::Insn::F64GuardNonnegative { val: x, state });
            }
            let root = fun.push_insn(block, hir::Insn::F64UnaryOp { op: hir::F64UnaryOp::Sqrt, val: x });
            let res = if exp == 0.5 {
                root
            } else {
                let one = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CDouble(1.0) });
                fun.push_insn(block, hir::Insn::F64BinOp { op: hir::F64BinOp::Div, left: one, right: root })
            };
            return Some(box_f64_result(fun, block, res, state));
        }
    }

    let recv = float_op_operand_f64(fun, block, recv, true, state)?;
    if !is_nonnegative_f64(fun, recv, 0) {
        return None;
    }
    let other = float_op_operand_f64(fun, block, other, false, state)?;
    let result = fun.push_insn(block, hir::Insn::F64Pow { left: recv, right: other });
    Some(box_f64_result(fun, block, result, state))
}

fn inline_math_sqrt(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[arg] = args else { return None; };
    let arg = float_op_operand_f64(fun, block, arg, false, state)?;
    if !is_nonnegative_f64(fun, arg, 0) {
        fun.push_insn(block, hir::Insn::F64GuardNonnegative { val: arg, state });
    }
    let result = fun.push_insn(block, hir::Insn::F64UnaryOp { op: hir::F64UnaryOp::Sqrt, val: arg });
    Some(box_f64_result(fun, block, result, state))
}

fn inline_math_sin(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[arg] = args else { return None; };
    let arg = float_op_operand_f64(fun, block, arg, false, state)?;
    let result = fun.push_insn(block, hir::Insn::F64Sin { val: arg });
    Some(box_f64_result(fun, block, result, state))
}

fn inline_math_cos(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[arg] = args else { return None; };
    let arg = float_op_operand_f64(fun, block, arg, false, state)?;
    let result = fun.push_insn(block, hir::Insn::F64Cos { val: arg });
    Some(box_f64_result(fun, block, result, state))
}

fn is_nonnegative_f64(fun: &hir::Function, val: hir::InsnId, depth: usize) -> bool {
    if depth > 8 {
        return false;
    }
    match fun.find_ref(val) {
        &hir::Insn::Const { val: hir::Const::CDouble(val) } => val >= 0.0 || val.is_nan(),
        &hir::Insn::Const { val: hir::Const::Value(val) } if val.flonum_p() => {
            let val = val.as_flonum_f64();
            val >= 0.0 || val.is_nan()
        }
        &hir::Insn::Const { val: hir::Const::Value(val) } if val.fixnum_p() => val.as_fixnum() >= 0,
        &hir::Insn::UnboxFloat { val } | &hir::Insn::UnboxRubyFloat { val } | &hir::Insn::FixnumToF64 { val } => {
            is_nonnegative_f64(fun, val, depth + 1)
        }
        &hir::Insn::F64UnaryOp { op: hir::F64UnaryOp::Abs | hir::F64UnaryOp::Sqrt, .. } => true,
        &hir::Insn::F64BinOp { op: hir::F64BinOp::Mul, left, right } if left == right => true,
        &hir::Insn::F64BinOp { op: hir::F64BinOp::Div, left, right } => {
            is_nonnegative_f64(fun, left, depth + 1) && is_positive_f64(fun, right, depth + 1)
        }
        &hir::Insn::F64BinOp { op: hir::F64BinOp::Add, left, right } => {
            is_nonnegative_f64(fun, left, depth + 1) && is_nonnegative_f64(fun, right, depth + 1)
        }
        _ => false,
    }
}

fn is_positive_f64(fun: &hir::Function, val: hir::InsnId, depth: usize) -> bool {
    if depth > 8 {
        return false;
    }
    match fun.find_ref(val) {
        &hir::Insn::Const { val: hir::Const::CDouble(val) } => val > 0.0 || val.is_nan(),
        &hir::Insn::Const { val: hir::Const::Value(val) } if val.flonum_p() => {
            let val = val.as_flonum_f64();
            val > 0.0 || val.is_nan()
        }
        &hir::Insn::Const { val: hir::Const::Value(val) } if val.fixnum_p() => val.as_fixnum() > 0,
        &hir::Insn::UnboxFloat { val } | &hir::Insn::UnboxRubyFloat { val } | &hir::Insn::FixnumToF64 { val } => {
            is_positive_f64(fun, val, depth + 1)
        }
        _ => false,
    }
}

fn inline_float_zero_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CDouble(0.0) });
    Some(fun.push_insn(block, hir::Insn::F64BoolCmp { op: hir::F64BoolCmpOp::Eq, left: val, right: zero }))
}

fn inline_float_positive_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CDouble(0.0) });
    Some(fun.push_insn(block, hir::Insn::F64BoolCmp { op: hir::F64BoolCmpOp::Gt, left: val, right: zero }))
}

fn inline_float_negative_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CDouble(0.0) });
    Some(fun.push_insn(block, hir::Insn::F64BoolCmp { op: hir::F64BoolCmpOp::Lt, left: val, right: zero }))
}

fn inline_float_to_i(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    let val = float_op_operand_f64(fun, block, recv, true, state)?;
    Some(fun.push_insn(block, hir::Insn::F64ToFixnum { val, state }))
}

fn try_inline_float_bool_cmp(fun: &mut hir::Function, block: hir::BlockId, op: hir::F64BoolCmpOp, bop: u32, recv: hir::InsnId, other: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !basic_op_unredefined(bop, FLOAT_REDEFINED_OP_FLAG) {
        return None;
    }
    if can_float_compare_operand(fun, recv, state) && fun.likely_a(other, types::Fixnum, state) {
        let recv = float_op_operand_f64(fun, block, recv, true, state)?;
        let other = coerce_float_op_operand(fun, block, other, types::Fixnum, state);
        return Some(fun.push_insn(block, hir::Insn::F64FixnumBoolCmp { op, left: recv, right: other }));
    }
    if can_float_compare_operand(fun, recv, state) && can_float_compare_operand(fun, other, state) {
        let recv = float_op_operand_f64(fun, block, recv, true, state)?;
        let other = float_op_operand_f64(fun, block, other, true, state)?;
        return Some(fun.push_insn(block, hir::Insn::F64BoolCmp { op, left: recv, right: other }));
    }
    None
}

fn inline_float_eq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if let Some(res) = try_inline_float_bool_cmp(fun, block, hir::F64BoolCmpOp::Eq, BOP_EQ, recv, other, state) {
        return Some(res);
    }
    // Heuristic: Objects get compared to nil a lot, so we can optimize that case:
    // * `Float#==` (`rb_float_equal`) checks if the other object is not `Integer`/`Float`, and, if not,
    //   dispatches to `#==` on the other object. If the other object is `nil` and `NilClass#==`
    //   (`rb_obj_equal`, pointer equality) has not been redefined, it returns `Qfalse`
    if fun.is_a(other, types::NilClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cNilClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    // Same with TrueClass.
    if fun.is_a(other, types::TrueClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cTrueClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    // Same with FalseClass.
    if fun.is_a(other, types::FalseClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cFalseClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    None
}

fn inline_float_gt(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_bool_cmp(fun, block, hir::F64BoolCmpOp::Gt, BOP_GT, recv, other, state)
}

fn inline_float_ge(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_bool_cmp(fun, block, hir::F64BoolCmpOp::Ge, BOP_GE, recv, other, state)
}

fn inline_float_lt(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_bool_cmp(fun, block, hir::F64BoolCmpOp::Lt, BOP_LT, recv, other, state)
}

fn inline_float_le(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_float_bool_cmp(fun, block, hir::F64BoolCmpOp::Le, BOP_LE, recv, other, state)
}

fn try_inline_fixnum_float_op(fun: &mut hir::Function, block: hir::BlockId, op: hir::F64BinOp, bop: u32, left: hir::InsnId, right: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !basic_op_unredefined(bop, INTEGER_REDEFINED_OP_FLAG) {
        return None;
    }
    if fun.likely_a(left, types::Fixnum, state) && can_float_compare_operand(fun, right, state) {
        let left = fun.coerce_to(block, left, types::Fixnum, state);
        let left = fun.push_insn(block, hir::Insn::FixnumToF64 { val: left });
        let right = float_op_operand_f64(fun, block, right, false, state)?;
        let result = fun.push_insn(block, hir::Insn::F64BinOp { op, left, right });
        return Some(box_f64_result(fun, block, result, state));
    }
    None
}

fn try_inline_fixnum_float_compare(fun: &mut hir::Function, block: hir::BlockId, op: hir::F64BoolCmpOp, bop: u32, left: hir::InsnId, right: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !basic_op_unredefined(bop, INTEGER_REDEFINED_OP_FLAG) {
        return None;
    }
    if fun.likely_a(left, types::Fixnum, state) && can_float_compare_operand(fun, right, state) {
        let left = fun.coerce_to(block, left, types::Fixnum, state);
        let right = float_op_operand_f64(fun, block, right, false, state)?;
        return Some(fun.push_insn(block, hir::Insn::F64FixnumBoolCmp { op, left: right, right: left }));
    }
    None
}

fn try_inline_fixnum_op(fun: &mut hir::Function, block: hir::BlockId, f: &dyn Fn(hir::InsnId, hir::InsnId) -> hir::Insn, bop: u32, left: hir::InsnId, right: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !unsafe { rb_BASIC_OP_UNREDEFINED_P(bop, INTEGER_REDEFINED_OP_FLAG) } {
        // If the basic operation is already redefined, we cannot optimize it.
        return None;
    }
    if fun.likely_a(left, types::Fixnum, state) && fun.likely_a(right, types::Fixnum, state) {
        let left = fun.coerce_to(block, left, types::Fixnum, state);
        let right = fun.coerce_to(block, right, types::Fixnum, state);
        return Some(fun.push_insn(block, f(left, right)));
    }
    None
}

fn constant_shift_amount(fun: &hir::Function, other: hir::InsnId) -> Option<u8> {
    let other_value = fun.type_of(other).fixnum_value()?;
    u8::try_from(other_value).ok().filter(|&amount| amount < 64)
}

fn try_inline_fixnum_shift(fun: &mut hir::Function, block: hir::BlockId, f: &dyn Fn(hir::InsnId) -> hir::Insn, bop: u32, left: hir::InsnId, state: hir::InsnId) -> Option<hir::InsnId> {
    if !unsafe { rb_BASIC_OP_UNREDEFINED_P(bop, INTEGER_REDEFINED_OP_FLAG) } {
        // If the basic operation is already redefined, we cannot optimize it.
        return None;
    }
    if fun.likely_a(left, types::Fixnum, state) {
        let left = fun.coerce_to(block, left, types::Fixnum, state);
        return Some(fun.push_insn(block, f(left)));
    }
    None
}

fn inline_integer_eq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if let Some(result) = try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumEq { left, right }, BOP_EQ, recv, other, state) {
        return Some(result);
    }
    if let Some(result) = try_inline_fixnum_float_compare(fun, block, hir::F64BoolCmpOp::Eq, BOP_EQ, recv, other, state) {
        return Some(result);
    }
    // Heuristic: Objects get compared to nil a lot, so we can optimize that case:
    // * `Integer#==` (`num_equal`) checks if the other object is not `Integer`/`Float`, and, if not,
    //   dispatches to `#==` on the other object. If the other object is `nil` and `NilClass#==`
    //   (`rb_obj_equal`, pointer equality) has not been redefined, it returns `Qfalse`
    if fun.is_a(other, types::NilClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cNilClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    // Same with TrueClass.
    if fun.is_a(other, types::TrueClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cTrueClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    // Same with FalseClass.
    if fun.is_a(other, types::FalseClass)
        && fun.assume_expected_cfunc(block, unsafe { rb_cFalseClass }, ID!(eq), rb_obj_equal as _, state) {
        return Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }));
    }
    None
}

fn inline_integer_plus(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumAdd { left, right, state }, BOP_PLUS, recv, other, state)
        .or_else(|| try_inline_fixnum_float_op(fun, block, hir::F64BinOp::Add, BOP_PLUS, recv, other, state))
}

fn inline_integer_minus(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumSub { left, right, state }, BOP_MINUS, recv, other, state)
        .or_else(|| try_inline_fixnum_float_op(fun, block, hir::F64BinOp::Sub, BOP_MINUS, recv, other, state))
}

fn inline_integer_mult(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumMult { left, right, state }, BOP_MULT, recv, other, state)
        .or_else(|| try_inline_fixnum_float_op(fun, block, hir::F64BinOp::Mul, BOP_MULT, recv, other, state))
}

fn inline_integer_div(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumDiv { left, right, state }, BOP_DIV, recv, other, state)
        .or_else(|| try_inline_fixnum_float_op(fun, block, hir::F64BinOp::Div, BOP_DIV, recv, other, state))
}

fn inline_integer_mod(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumMod { left, right, state }, BOP_MOD, recv, other, state)
}

fn inline_integer_and(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumAnd { left, right, }, BOP_AND, recv, other, state)
}

fn inline_integer_or(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumOr { left, right, }, BOP_OR, recv, other, state)
}

fn inline_integer_anybits_p(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[mask] = args else { return None; };
    if fun.likely_a(recv, types::Fixnum, state) && fun.likely_a(mask, types::Fixnum, state) {
        let recv = fun.coerce_to(block, recv, types::Fixnum, state);
        let mask = fun.coerce_to(block, mask, types::Fixnum, state);
        // Like int_anybits_p, test for overlapping bits. FixnumAnd returns a
        // tagged Fixnum, so compare against tagged Fixnum zero.
        let bits = fun.push_insn(block, hir::Insn::FixnumAnd { left: recv, right: mask });
        let zero = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(VALUE::fixnum_from_usize(0)) });
        let any_bits = fun.push_insn(block, hir::Insn::IsBitNotEqual { left: bits, right: zero });
        return Some(fun.push_insn(block, hir::Insn::BoxBool { val: any_bits }));
    }
    None
}

fn inline_integer_gt(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumGt { left, right }, BOP_GT, recv, other, state)
        .or_else(|| try_inline_fixnum_float_compare(fun, block, hir::F64BoolCmpOp::Lt, BOP_GT, recv, other, state))
}

fn inline_integer_ge(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumGe { left, right }, BOP_GE, recv, other, state)
        .or_else(|| try_inline_fixnum_float_compare(fun, block, hir::F64BoolCmpOp::Le, BOP_GE, recv, other, state))
}

fn inline_integer_lt(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumLt { left, right }, BOP_LT, recv, other, state)
        .or_else(|| try_inline_fixnum_float_compare(fun, block, hir::F64BoolCmpOp::Gt, BOP_LT, recv, other, state))
}

fn inline_integer_le(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    try_inline_fixnum_op(fun, block, &|left, right| hir::Insn::FixnumLe { left, right }, BOP_LE, recv, other, state)
        .or_else(|| try_inline_fixnum_float_compare(fun, block, hir::F64BoolCmpOp::Ge, BOP_LE, recv, other, state))
}

fn inline_integer_lshift(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    // Only convert to FixnumLShift if we know the shift amount is known at compile-time and could
    // plausibly create a fixnum.
    let shift_amount = constant_shift_amount(fun, other)?;
    try_inline_fixnum_shift(fun, block, &|left| hir::Insn::FixnumLShift { left, shift_amount, state }, BOP_LTLT, recv, state)
}

fn inline_integer_rshift(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    // Only convert to FixnumRShift if we know the shift amount is known at compile-time and could
    // plausibly create a fixnum.
    // TODO(max): If other_value > 63, rewrite to constant zero.
    let shift_amount = constant_shift_amount(fun, other)?;
    try_inline_fixnum_shift(fun, block, &|left| hir::Insn::FixnumRShift { left, shift_amount }, BOP_GTGT, recv, state)
}

fn inline_integer_aref(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[index] = args else { return None; };

    // Optimize a compile-time constant index that fits in the Fixnum payload as a bit test.
    // A Fixnum payload is VALUE_BITS - 1 bits wide (one bit is the tag), so its highest
    // (sign) bit is at index VALUE_BITS - 2.
    const FIXNUM_SIGN_BIT_INDEX: i64 = VALUE_BITS as i64 - 2;
    if fun.likely_a(recv, types::Fixnum, state) {
        if let Some(index_value) = fun.type_of(index).fixnum_value() {
            if (0..=FIXNUM_SIGN_BIT_INDEX).contains(&index_value) {
                // Optimize `recv[i]` into `(recv >> i) & 1`.
                let recv = fun.coerce_to(block, recv, types::Fixnum, state);
                let shifted = fun.push_insn(block, hir::Insn::FixnumRShift { left: recv, shift_amount: index_value as u8 });
                let mask = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(VALUE::fixnum_from_usize(1)) });
                return Some(fun.push_insn(block, hir::Insn::FixnumAnd { left: shifted, right: mask }));
            }
        }
    }
    // Use a C call (FixnumAref) for any other (e.g. non-constant) index.
    if fun.likely_a(recv, types::Fixnum, state) && fun.likely_a(index, types::Fixnum, state) {
        let recv = fun.coerce_to(block, recv, types::Fixnum, state);
        let index = fun.coerce_to(block, index, types::Fixnum, state);
        let result = fun.push_insn(block, hir::Insn::FixnumAref { recv, index });
        return Some(result);
    }
    None
}

fn inline_basic_object_eq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    let c_result = fun.push_insn(block, hir::Insn::IsBitEqual { left: recv, right: other });
    let result = fun.push_insn(block, hir::Insn::BoxBool { val: c_result });
    Some(result)
}

fn inline_bool_negate(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[_self, val] = args else { return None; };
    Some(fun.push_insn(block, hir::Insn::BoolNegate { val }))
}

fn inline_basic_object_not(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    if fun.type_of(recv).is_known_truthy() {
        let result = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) });
        return Some(result);
    }
    if fun.type_of(recv).is_known_falsy() {
        let result = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qtrue) });
        return Some(result);
    }
    None
}

fn inline_class_allocate(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }

    // Inline only in the case we have a leaf allocator
    fun.try_inline_object_alloc(block, recv, state)
}

fn inline_class_superclass(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    // Class#superclass takes no arguments; calls with the wrong argc bail out with
    // ArgcParamMismatch before inlining is attempted.
    debug_assert!(args.is_empty(), "Class#superclass takes no arguments");
    // A class's superclass cannot change after the class is created (prepending a module only
    // inserts ICLASSes, which superclass skips), so fold the lookup when the receiver is a
    // compile-time constant.
    let recv_class = fun.type_of(recv).ruby_object()?;
    if !unsafe { RB_TYPE_P(recv_class, RUBY_T_CLASS) } { return None; }
    let superclass = unsafe { rb_class_superclass(recv_class) };
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(superclass) }))
}

fn inline_basic_object_initialize(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    let result = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qnil) });
    Some(result)
}

/// Inline the positional (non-`keyword_init`) case of `Struct#initialize`
/// (`rb_struct_initialize_m`): store each argument into its member slot and nil out the members
/// the caller left off the end.
fn inline_struct_initialize(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    // Check our pre-conditions. We need to know that:

    // (1) the receiver class is a known class
    let class = fun.type_of(recv).exact_ruby_class()?;

    // The exact class is the singleton class when the receiver has one. rb_struct_initialize_m
    // looks up keyword_init and the members through rb_obj_class(self), so ask the struct helpers
    // about that class too rather than rely on them resolving a singleton class for us.
    let class = unsafe { rb_class_real(class) };

    // (2) with a known number of members
    let num_members = unsafe { rb_zjit_struct_num_members(class) };
    debug_assert!(num_members >= 0, "rb_zjit_struct_num_members returned a negative value");

    // (3) which also matches the number of arguments passed (more values than the struct has
    //     members raises ArgumentError; leave that to the interpreter)
    if args.len() as i64 > num_members { return None; }

    // (4) the constructor isn't expecting keyword parameters (or it's ok to nil-fill the whole
    //     instance)
    if !args.is_empty() && unsafe { rb_struct_s_keyword_init(class) }.test() { return None; }

    // (5) and the number of members is small enough to inline without bloating the generated code
    const MEMBER_LIMIT: i64 = 1 << 8;
    if num_members > MEMBER_LIMIT { return None; }

    // (6) the object is embedded, which simplifies the implementation (if we see some extended
    //     structs, we can support that reasonably easily later)
    //     Embeddedness depends only on the member count. See struct_embedded_p and struct_alloc.
    if !unsafe { rb_zjit_struct_embedded_p(num_members) } { return None; }

    // #initialize calls rb_struct_modify
    fun.guard_not_frozen(block, recv, state);

    // Initialize all the members, either to the argument passed in or nil if it wasn't supplied.
    let nil = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qnil) });
    if num_members > 0 {
        let num_bits = types::BasicObject.num_bits();
        for index in 0..num_members {
            // Name the slots after their members so these stores line up with the LoadFields that
            // the struct reader methods compile to.
            let id = unsafe { rb_zjit_struct_member_id(class, index) }.into();
            let offset = RUBY_OFFSET_RSTRUCT_AS_ARY + SIZEOF_VALUE_I32 * index as i32;
            match args.get(index as usize) {
                Some(&val) => {
                    fun.push_insn(block, hir::Insn::StoreField { recv, id, offset, val, num_bits });
                    fun.write_barrier(block, recv, val);
                }
                // nil is an immediate, so the tail needs no write barrier.
                None => {
                    fun.push_insn(block, hir::Insn::StoreField { recv, id, offset, val: nil, num_bits });
                }
            }
        }
    }

    Some(nil)
}

fn inline_nilclass_nil_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qtrue) }))
}

fn inline_nilclass_to_s(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    // Just returns static constant rb_cNilClass_to_s
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(unsafe { rb_nil_to_s(Qnil) }) }))
}

fn inline_eqq(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    let recv_class = fun.type_of(recv).runtime_exact_ruby_class()?;
    if !fun.assume_expected_cfunc(block, recv_class, ID!(eq), rb_obj_equal as _, state) {
        return None;
    }
    let c_result = fun.push_insn(block, hir::Insn::IsBitEqual { left: recv, right: other });
    let result = fun.push_insn(block, hir::Insn::BoxBool { val: c_result });
    Some(result)
}

fn inline_kernel_is_a_p(fun: &mut hir::Function, block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[other] = args else { return None; };
    if fun.is_a(other, types::Class) {
        let result = fun.push_insn(block, hir::Insn::IsA { val: recv, class: other });
        return Some(result);
    }
    None
}

fn inline_kernel_nil_p(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    if !args.is_empty() { return None; }
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(Qfalse) }))
}

fn inline_kernel_respond_to_p(
    fun: &mut hir::Function,
    block: hir::BlockId,
    recv: hir::InsnId,
    args: &[hir::InsnId],
    state: hir::InsnId,
) -> Option<hir::InsnId> {
    // Parse arguments: respond_to?(method_name, allow_priv = false)
    let (method_name, allow_priv) = match *args {
        [method_name] => (method_name, false),
        [method_name, arg] => match fun.type_of(arg) {
            t if t.is_known_truthy() => (method_name, true),
            t if t.is_known_falsy() => (method_name, false),
            // Unknown type; bail out
            _ => return None,
        },
        // Unknown args; bail out
        _ => return None,
    };

    // Method name must be a static symbol
    let method_name = fun.type_of(method_name).ruby_object()?;
    if !method_name.static_sym_p() {
        return None;
    }

    // The receiver must have a known class to call `respond_to?` on
    // TODO: This is technically overly strict. This would also work if all of the
    // observed objects at this point agree on `respond_to?` and we can add many patchpoints.
    let recv_class = fun.type_of(recv).runtime_exact_ruby_class()?;

    // Get the method ID and its corresponding callable method entry
    let mid = unsafe { rb_sym2id(method_name) };
    let target_cme = unsafe { rb_callable_method_entry_or_negative(recv_class, mid) };
    assert!(
        !target_cme.is_null(),
        "Should never be null, as in that case we will be returned a \"negative CME\""
    );

    let cme_def_type = unsafe { get_cme_def_type(target_cme) };

    // Cannot inline a refined method, since their refinement depends on lexical scope
    if cme_def_type == VM_METHOD_TYPE_REFINED {
        return None;
    }

    let visibility = match cme_def_type {
        VM_METHOD_TYPE_UNDEF => METHOD_VISI_UNDEF,
        _ => unsafe { METHOD_ENTRY_VISI(target_cme) },
    };

    let result = match (visibility, allow_priv) {
        // Method undefined, or private with include_all=false. Either way,
        // `respond_to?` falls back to `respond_to_missing?`
        (METHOD_VISI_UNDEF, _) | (METHOD_VISI_PRIVATE, false) => {
            let respond_to_missing = ID!(respond_to_missing);
            if unsafe { rb_method_basic_definition_p(recv_class, respond_to_missing) } == 0 {
                return None; // Custom definition of respond_to_missing?, so cannot inline
            }
            let respond_to_missing_cme =
                unsafe { rb_callable_method_entry(recv_class, respond_to_missing) };
            // Protect against redefinition of `respond_to_missing?`
            fun.push_insn(
                block,
                hir::Insn::PatchPoint {
                    invariant: hir::Invariant::NoTracePoint,
                    state,
                },
            );
            fun.push_insn(
                block,
                hir::Insn::PatchPoint {
                    invariant: hir::Invariant::MethodRedefined {
                        klass: recv_class,
                        method: respond_to_missing,
                        cme: respond_to_missing_cme,
                    },
                    state,
                },
            );
            Qfalse
        }
        // Public method or allow_priv=true: check if implemented
        (METHOD_VISI_PUBLIC, _) | (_, true) => {
            if cme_def_type == VM_METHOD_TYPE_NOTIMPLEMENTED {
                // C method with rb_f_notimplement(). `respond_to?` returns false
                // without consulting `respond_to_missing?`. See also: rb_add_method_cfunc()
                Qfalse
            } else {
                Qtrue
            }
        }
        (_, _) => return None, // not public and include_all not known, can't compile
    };
    // Check singleton class assumption first, before emitting other patchpoints
    if !fun.assume_no_singleton_classes(block, recv_class, state) {
        return None;
    }
    fun.push_insn(block, hir::Insn::PatchPoint { invariant: hir::Invariant::NoTracePoint, state });
    fun.push_insn(block, hir::Insn::PatchPoint {
        invariant: hir::Invariant::MethodRedefined {
            klass: recv_class,
            method: mid,
            cme: target_cme
        }, state
    });
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(result) }))
}

fn inline_kernel_dup(fun: &mut hir::Function, _block: hir::BlockId, recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[] = args else { return None; };
    // rb_obj_dup skips the call for "special objects". We don't check for
    // bignum/float/rational/complex here because Numeric#dup defines its own no-op `dup` method.
    //
    //   static inline int
    //   special_object_p(VALUE obj)
    //   {
    //       if (SPECIAL_CONST_P(obj)) return TRUE;
    //       switch (BUILTIN_TYPE(obj)) {
    //         case T_BIGNUM:
    //         case T_FLOAT:
    //         case T_SYMBOL:
    //         case T_RATIONAL:
    //         case T_COMPLEX:
    //           /* not a comprehensive list */
    //           return TRUE;
    //         default:
    //           return FALSE;
    //       }
    //   }
    if fun.is_a(recv, types::Immediate.union(types::DynamicSymbol)) {
        return Some(recv);
    }
    None
}

fn inline_kernel_class(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let recv_class = fun.type_of(recv).runtime_exact_ruby_class()?;
    let real_class = unsafe { rb_class_real(recv_class) };
    Some(fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(real_class) }))
}

/// Inline `fixnum_inc(ec, self, num)` implies FixnumAdd(num, 1).
/// num is always a Fixnum (starts at 0 and is incremented by fixnum_inc).
fn inline_fixnum_inc(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[_self, num] = args else { return None; };
    let one = fun.push_insn(block, hir::Insn::Const { val: hir::Const::Value(VALUE::fixnum_from_usize(1)) });
    let result = fun.push_insn(block, hir::Insn::FixnumAdd { left: num, right: one, state });
    Some(result)
}

/// Inline `ary_at(ec, self, index)` implies ArrayAref.
/// Called from Array#each etc. where self is Array and index is in bounds.
fn inline_ary_at(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv, index] = args else { return None; };
    let recv = fun.push_insn(block, hir::Insn::RefineType { val: recv, new_type: types::Array });
    let index = fun.push_insn(block, hir::Insn::UnboxFixnum { val: index });
    let result = fun.push_insn(block, hir::Insn::ArrayAref { array: recv, index });
    Some(result)
}

/// Inline `ary_at_end(ec, self, index)` implies index >= ArrayLength(self).
/// Called from Array#each etc. where self is Array and index is Fixnum.
fn inline_ary_at_end(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv, index] = args else { return None; };
    let recv = fun.push_insn(block, hir::Insn::RefineType { val: recv, new_type: types::Array });
    let length_cint = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
    let length = fun.push_insn(block, hir::Insn::BoxFixnum { val: length_cint, state });
    let result = fun.push_insn(block, hir::Insn::FixnumGe { left: index, right: length });
    Some(result)
}

fn inline_ary_first(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let recv = fun.push_insn(block, hir::Insn::RefineType { val: recv, new_type: types::Array });
    let length = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
    let index = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(0) });
    let result = fun.push_insn(block, hir::Insn::ArrayArefChecked { array: recv, index, length });
    Some(result)
}

fn inline_ary_last(fun: &mut hir::Function, block: hir::BlockId, _recv: hir::InsnId, args: &[hir::InsnId], _state: hir::InsnId) -> Option<hir::InsnId> {
    let &[recv] = args else { return None; };
    let recv = fun.push_insn(block, hir::Insn::RefineType { val: recv, new_type: types::Array });
    let length = fun.push_insn(block, hir::Insn::ArrayLength { array: recv });
    let last = fun.push_insn(block, hir::Insn::Const { val: hir::Const::CInt64(-1) });
    let index = fun.push_insn(block, hir::Insn::AdjustBounds { index: last, length });
    let result = fun.push_insn(block, hir::Insn::ArrayArefChecked { array: recv, index, length });
    Some(result)
}
