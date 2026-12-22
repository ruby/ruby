//! This module deals with making relevant C functions available to Rust ZJIT.
//! Some C functions we use we maintain, some are public C extension APIs,
//! some are internal CRuby APIs.
//!
//! ## General notes about linking
//!
//! The ZJIT crate compiles to a native static library, which for our purposes
//! we can understand as a collection of object files. On ELF platforms at least,
//! object files can refer to "external symbols" which we could take some
//! liberty and understand as assembly labels that refer to code defined in other
//! object files resolved when linking. When we are linking, say to produce miniruby,
//! the linker resolves and put concrete addresses for each usage of C function in
//! the Rust static library.
//!
//! By declaring external functions and using them, we are asserting the symbols
//! we use have definition in one of the object files we pass to the linker. Declaring
//! a function here that has no definition anywhere causes a linking error.
//!
//! There are more things going on during linking and this section makes a lot of
//! simplifications but hopefully this gives a good enough working mental model.
//!
//! ## Difference from example in the Rustonomicon
//!
//! You might be wondering about why this is different from the [FFI example]
//! in the Nomicon, an official book about Unsafe Rust.
//!
//! There is no `#[link]` attribute because we are not linking against an external
//! library, but rather implicitly asserting that we'll supply a concrete definition
//! for all C functions we call, similar to how pure C projects put functions
//! across different compilation units and link them together.
//!
//! TODO(alan): is the model different enough on Windows that this setup is unworkable?
//!             Seems prudent to at least learn more about Windows binary tooling before
//!             committing to a design.
//!
//! Alan recommends reading the Nomicon cover to cover as he thinks the book is
//! not very long in general and especially for something that can save hours of
//! debugging Undefined Behavior (UB) down the road.
//!
//! UBs can cause Safe Rust to crash, at which point it's hard to tell which
//! usage of `unsafe` in the codebase invokes UB. Providing safe Rust interface
//! wrapping `unsafe` Rust is a good technique, but requires practice and knowledge
//! about what's well defined and what's undefined.
//!
//! For an extremely advanced example of building safe primitives using Unsafe Rust,
//! see the [GhostCell] paper. Some parts of the paper assume less background knowledge
//! than other parts, so there should be learning opportunities in it for all experience
//! levels.
//!
//! ## Binding generation
//!
//! For the moment declarations on the Rust side are hand written. The code is boilerplate
//! and could be generated automatically with a custom tooling that depend on
//! rust-lang/rust-bindgen. The output Rust code could be checked in to version control
//! and verified on CI like `make update-deps`.
//!
//! Upsides for this design:
//!  - the ZJIT static lib that links with miniruby and friends will not need bindgen
//!    as a dependency at all. This is an important property so Ruby end users can
//!    build a ZJIT enabled Ruby with no internet connection using a release tarball
//!  - Less hand-typed boilerplate
//!  - Helps reduce risk of C definitions and Rust declaration going out of sync since
//!    CI verifies synchronicity
//!
//! Downsides and known unknowns:
//!  - Using rust-bindgen this way seems unusual. We might be depending on parts
//!    that the project is not committed to maintaining
//!  - This setup assumes rust-bindgen gives deterministic output, which can't be taken
//!    for granted
//!  - ZJIT contributors will need to install libclang on their system to get rust-bindgen
//!    to work if they want to run the generation tool locally
//!
//! The elephant in the room is that we'll still need to use Unsafe Rust to call C functions,
//! and the binding generation can't magically save us from learning Unsafe Rust.
//!
//!
//! [FFI example]: https://doc.rust-lang.org/nomicon/ffi.html
//! [GhostCell]: http://plv.mpi-sws.org/rustbelt/ghostcell/

// CRuby types use snake_case. Allow them so we use one name across languages.
#![allow(non_camel_case_types)]
// A lot of imported CRuby globals aren't all-caps
#![allow(non_upper_case_globals)]
#![allow(clippy::upper_case_acronyms)]

use std::convert::From;
use std::ffi::{c_void, CString, CStr};
use std::fmt::{Debug, Display, Formatter};
use std::os::raw::{c_char, c_int, c_long, c_uint};
use std::panic::{catch_unwind, AssertUnwindSafe, UnwindSafe};
use std::ptr::NonNull;

use crate::cast::IntoUsize;

// We check that we can do this with the configure script and a couple of
// static asserts. u64 and not usize to play nice with lowering to x86.
pub type size_t = u64;

/// A type alias for the redefinition flags coming from CRuby. These are just
/// shifted 1s but not explicitly an enum.
pub type RedefinitionFlag = u32;

#[allow(unsafe_op_in_unsafe_fn)]
#[allow(dead_code)]
#[allow(non_snake_case)] // bindgen names bitfield raw accessors like `type__raw`
#[allow(clippy::all)] // warning meant to help with reading; not useful for generated code
#[allow(unknown_lints, unnecessary_transmutes)] // bindgen converts bool bitfields with transmute
mod autogened {
    use super::*;
    // Textually include output from rust-bindgen as suggested by its user guide.
    include!("cruby_bindings.inc.rs");
}
pub use autogened::*;

// TODO: For #defines that affect memory layout, we need to check for them
// on build and fail if they're wrong. e.g. USE_FLONUM *must* be true.

// These are functions we expose from C files, not in any header.
// Parsing it would result in a lot of duplicate definitions.
// Use bindgen for functions that are defined in headers or in zjit.c.
unsafe extern "C" {
    pub fn rb_check_overloaded_cme(
        me: *const rb_callable_method_entry_t,
        ci: *const rb_callinfo,
    ) -> *const rb_callable_method_entry_t;

    pub fn rb_jit_iseq_mark_ep_escape_recorded(iseq: IseqPtr);
    pub fn rb_jit_iseq_ep_escape_recorded_p(iseq: IseqPtr) -> bool;

    // Floats within range will be encoded without creating objects in the heap.
    // (Range is 0x3000000000000001 to 0x4fffffffffffffff (1.7272337110188893E-77 to 2.3158417847463237E+77).
    pub fn rb_float_new(d: f64) -> VALUE;

    pub fn rb_hash_empty_p(hash: VALUE) -> VALUE;
    pub fn rb_ary_new_from_args(n: c_long, ...) -> VALUE;
    pub fn rb_str_setbyte(str: VALUE, index: VALUE, value: VALUE) -> VALUE;
    pub fn rb_str_getbyte(str: VALUE, index: VALUE) -> VALUE;
    pub fn rb_vm_splat_array(flag: VALUE, ary: VALUE) -> VALUE;
    pub fn rb_jit_fix_div_fix(x: VALUE, y: VALUE) -> VALUE;
    pub fn rb_jit_fix_mod_fix(x: VALUE, y: VALUE) -> VALUE;
    pub fn rb_vm_concat_array(ary1: VALUE, ary2st: VALUE) -> VALUE;
    pub fn rb_vm_get_special_object(reg_ep: *const VALUE, value_type: vm_special_object_type) -> VALUE;
    pub fn rb_vm_concat_to_array(ary1: VALUE, ary2st: VALUE) -> VALUE;
    pub fn rb_vm_defined(
        ec: EcPtr,
        reg_cfp: CfpPtr,
        op_type: rb_num_t,
        obj: VALUE,
        v: VALUE,
    ) -> bool;
    pub fn rb_vm_set_ivar_id(obj: VALUE, idx: u32, val: VALUE) -> VALUE;
    pub fn rb_vm_setinstancevariable(iseq: IseqPtr, obj: VALUE, id: ID, val: VALUE, ic: IVC);
    pub fn rb_vm_getinstancevariable(iseq: IseqPtr, obj: VALUE, id: ID, ic: IVC) -> VALUE;
    pub fn rb_aliased_callable_method_entry(
        me: *const rb_callable_method_entry_t,
    ) -> *const rb_callable_method_entry_t;
    pub fn rb_vm_getclassvariable(iseq: IseqPtr, cfp: CfpPtr, id: ID, ic: ICVARC) -> VALUE;
    pub fn rb_vm_setclassvariable(
        iseq: IseqPtr,
        cfp: CfpPtr,
        id: ID,
        val: VALUE,
        ic: ICVARC,
    ) -> VALUE;
    pub fn rb_vm_ic_hit_p(ic: IC, reg_ep: *const VALUE) -> bool;
    pub fn rb_vm_stack_canary() -> VALUE;
    pub fn rb_vm_push_cfunc_frame(cme: *const rb_callable_method_entry_t, recv_idx: c_int);
    pub fn rb_obj_class(klass: VALUE) -> VALUE;
    pub fn rb_define_method(
        klass: VALUE,
        mid: *const c_char,
        func: Option<unsafe extern "C" fn(args: VALUE) -> VALUE>,
        arity: c_int,
    );
    pub fn rb_vm_objtostring(reg_cfp: CfpPtr, recv: VALUE, cd: *const rb_call_data) -> VALUE;
}

// Renames
pub use rb_insn_name as raw_insn_name;
pub use rb_get_ec_cfp as get_ec_cfp;
pub use rb_get_cfp_iseq as get_cfp_iseq;
pub use rb_get_cfp_pc as get_cfp_pc;
pub use rb_get_cfp_sp as get_cfp_sp;
pub use rb_get_cme_def_type as get_cme_def_type;
pub use rb_get_cme_def_body_attr_id as get_cme_def_body_attr_id;
pub use rb_get_cme_def_body_optimized_type as get_cme_def_body_optimized_type;
pub use rb_get_cme_def_body_optimized_index as get_cme_def_body_optimized_index;
pub use rb_get_cme_def_body_cfunc as get_cme_def_body_cfunc;
pub use rb_get_def_method_serial as get_def_method_serial;
pub use rb_get_def_original_id as get_def_original_id;
pub use rb_get_mct_argc as get_mct_argc;
pub use rb_get_mct_func as get_mct_func;
pub use rb_get_def_iseq_ptr as get_def_iseq_ptr;
pub use rb_iseq_encoded_size as get_iseq_encoded_size;
pub use rb_get_iseq_body_iseq_encoded as get_iseq_body_iseq_encoded;
pub use rb_get_iseq_body_stack_max as get_iseq_body_stack_max;
pub use rb_get_iseq_body_type as get_iseq_body_type;
pub use rb_get_iseq_body_local_table_size as get_iseq_body_local_table_size;
pub use rb_get_cikw_keyword_len as get_cikw_keyword_len;
pub use rb_get_cikw_keywords_idx as get_cikw_keywords_idx;
pub use rb_FL_TEST_RAW as FL_TEST_RAW;
pub use rb_RB_TYPE_P as RB_TYPE_P;
pub use rb_vm_ci_argc as vm_ci_argc;
pub use rb_vm_ci_mid as vm_ci_mid;
pub use rb_vm_ci_flag as vm_ci_flag;
pub use rb_METHOD_ENTRY_VISI as METHOD_ENTRY_VISI;
pub use rb_RCLASS_ORIGIN as RCLASS_ORIGIN;
pub use rb_jit_fix_mod_fix as rb_fix_mod_fix;

/// A YARV instruction opcode (`ruby_vminsn_type`), stored as a `u16` since there are only
/// `VM_INSTRUCTION_SIZE` (~259) instructions. Keeps enums that embed an opcode (e.g.
/// `SendFallbackReason::Uncategorized`) small.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VmInsnType(u16);

const _: () = assert!(VM_INSTRUCTION_SIZE <= u16::MAX as u32);

impl From<ruby_vminsn_type> for VmInsnType {
    fn from(opcode: ruby_vminsn_type) -> Self {
        assert!(opcode < VM_INSTRUCTION_SIZE, "opcode {opcode} out of range for a YARV instruction");
        Self(opcode as u16)
    }
}

impl IntoUsize for VmInsnType {
    fn to_usize(self) -> usize {
        self.0.to_usize()
    }
}

/// Helper so we can get a Rust string for insn_name()
pub fn insn_name(opcode: usize) -> String {
    if opcode >= VM_INSTRUCTION_SIZE.try_into().unwrap() {
        return "<unknown>".into();
    }
    unsafe {
        // Look up Ruby's NULL-terminated insn name string
        let op_name = raw_insn_name(VALUE(opcode));

        // Convert the op name C string to a Rust string and concat
        let op_name = CStr::from_ptr(op_name).to_str().unwrap();

        // Convert into an owned string
        op_name.to_string()
    }
}

pub fn insn_len(opcode: usize) -> u32 {
    unsafe {
        rb_insn_len(VALUE(opcode)).try_into().unwrap()
    }
}

/// We avoid using bindgen for `rb_iseq_constant_body` since its definition changes depending
/// on build configuration while we need one bindgen file that works for all configurations.
/// Use an opaque type for it instead.
/// See: <https://doc.rust-lang.org/nomicon/ffi.html#representing-opaque-structs>
#[repr(C)]
pub struct rb_iseq_constant_body {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}

/// An object handle similar to VALUE in the C code. Our methods assume
/// that this is a handle. Sometimes the C code briefly uses VALUE as
/// an unsigned integer type and don't necessarily store valid handles but
/// thankfully those cases are rare and don't cross the FFI boundary.
#[derive(Copy, Clone, PartialEq, Eq, Hash)]
#[repr(transparent)] // same size and alignment as simply `usize`
pub struct VALUE(pub usize);

/// An interned string. See [ids] and methods this type.
/// `0` is a sentinal value for IDs.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug, Hash)]
pub struct ID(pub ::std::os::raw::c_ulong);

/// Pointer to an ISEQ
pub type IseqPtr = *const rb_iseq_t;

/// Index of a YARV instruction within an ISEQ's bytecode array.
pub type YarvInsnIdx = usize;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct ShapeId(pub u32);

 #[derive(PartialEq, Eq)]
pub enum ShapeLayout {
    RObject,
    RClass,
    Extended,
    Other,
}

pub const INVALID_SHAPE_ID: ShapeId = ShapeId(rb_invalid_shape_id);

impl ShapeId {
    pub fn is_valid(self) -> bool {
        self != INVALID_SHAPE_ID
    }

    pub fn is_complex(self) -> bool {
        unsafe { rb_jit_shape_complex_p(self.0) }
    }

    pub fn is_frozen(self) -> bool {
        (self.0 & SHAPE_ID_FL_FROZEN) != 0
    }

    pub fn layout(self) -> ShapeLayout {
        match self.0 & SHAPE_ID_LAYOUT_MASK {
            SHAPE_ID_LAYOUT_ROBJECT => ShapeLayout::RObject,
            SHAPE_ID_LAYOUT_RCLASS => ShapeLayout::RClass,
            SHAPE_ID_LAYOUT_EXTENDED => ShapeLayout::Extended,
            SHAPE_ID_LAYOUT_OTHER => ShapeLayout::Other,
            layout => unreachable!("unknown shape layout bits: {layout:#x}"),
        }
    }
}

// Given an ISEQ pointer, convert PC to insn_idx
pub fn iseq_pc_to_insn_idx(iseq: IseqPtr, pc: *mut VALUE) -> Option<u16> {
    let pc_zero = unsafe { rb_iseq_pc_at_idx(iseq, 0) };
    unsafe { pc.offset_from(pc_zero) }.try_into().ok()
}

/// Given an ISEQ pointer and an instruction index, return an opcode.
pub fn iseq_opcode_at_idx(iseq: IseqPtr, insn_idx: u32) -> u32 {
    let pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };
    unsafe { rb_iseq_opcode_at_pc(iseq, pc) as u32 }
}

/// Return true if a given ISEQ starts with EP escaped to the heap on entry.
///
/// As of vm_push_frame(), EP is always equal to BP. However, after pushing
/// a frame, some ISEQ setups call vm_bind_update_env(), which redirects EP.
pub fn iseq_ep_starts_escaped(iseq: IseqPtr) -> bool {
    match unsafe { get_iseq_body_type(iseq) } {
        // The EP of the <main> frame points to TOPLEVEL_BINDING
        ISEQ_TYPE_MAIN |
        // eval frames point to the EP of another frame or scope
        ISEQ_TYPE_EVAL => true,
        _ => false,
    }
}

/// Return true if ZJIT may directly call this ISEQ from another JIT-compiled ISEQ.
pub fn iseq_supports_jit_entry(iseq: IseqPtr) -> bool {
    match unsafe { get_iseq_body_type(iseq) } {
        // These ISEQs are only entered by the interpreter.
        ISEQ_TYPE_MAIN | ISEQ_TYPE_EVAL => false,
        _ => true,
    }
}

/// Index of the local variable that has a rest parameter if any
pub fn iseq_rest_param_idx(params: &IseqParameters) -> Option<i32> {
    if params.flags.has_rest() {
        Some(params.rest_start())
    } else {
        None
    }
}

/// Compute the index of a local variable from its slot index
pub fn ep_offset_to_local_idx(iseq: IseqPtr, ep_offset: u32) -> usize {
    // Layout illustration
    // This is an array of VALUE
    //                                           | VM_ENV_DATA_SIZE |
    //                                           v                  v
    // low addr <+-------+-------+-------+-------+------------------+
    //           |local 0|local 1|  ...  |local n|       ....       |
    //           +-------+-------+-------+-------+------------------+
    //           ^       ^                       ^                  ^
    //           +-------+---local_table_size----+         cfp->ep--+
    //                   |                                          |
    //                   +------------------ep_offset---------------+
    //
    // See usages of local_var_name() from iseq.c for similar calculation.

    // Equivalent of iseq->body->local_table_size
    let local_table_size: i32 = unsafe { get_iseq_body_local_table_size(iseq) }
        .try_into()
        .unwrap();
    let op = (ep_offset - VM_ENV_DATA_SIZE) as i32;
    let local_idx = local_table_size - op - 1;
    assert!(local_idx >= 0 && local_idx < local_table_size);
    local_idx.try_into().unwrap()
}

/// Inverse of ep_offset_to_local_idx(). See [`ep_offset_to_local_idx`] for details.
pub fn local_idx_to_ep_offset(iseq: IseqPtr, local_idx: usize) -> i32 {
    let local_size = unsafe { get_iseq_body_local_table_size(iseq) };
    local_size_and_idx_to_ep_offset(local_size.to_usize(), local_idx)
}

/// Convert the number of locals and a local index to an offset from the EP
pub fn local_size_and_idx_to_ep_offset(local_size: usize, local_idx: usize) -> i32 {
    local_size as i32 - local_idx as i32 - 1 + VM_ENV_DATA_SIZE as i32
}

/// Convert the number of locals and a local index to an offset from the BP.
/// We don't move the SP register after entry, so we often use SP as BP.
pub fn local_size_and_idx_to_bp_offset(local_size: usize, local_idx: usize) -> i32 {
    local_size_and_idx_to_ep_offset(local_size, local_idx) + 1
}

/// Iterate over all existing ISEQs
pub fn for_each_iseq<F: FnMut(IseqPtr)>(mut callback: F) {
    unsafe extern "C" fn callback_wrapper(iseq: IseqPtr, data: *mut c_void) {
        // SAFETY: points to the local below
        let callback: *mut *mut dyn FnMut(IseqPtr) -> bool = data.cast();
        unsafe { (**callback)(iseq) };
    }
    let mut data: *mut dyn FnMut(IseqPtr) = &raw mut callback;
    let data: *mut *mut dyn FnMut(IseqPtr) = &raw mut data;
    unsafe { rb_jit_for_each_iseq(Some(callback_wrapper), data.cast()) };
}

/// Return a poison value to be set above the stack top to verify leafness.
pub fn vm_stack_canary() -> u64 {
    unsafe { rb_vm_stack_canary() }.as_u64()
}

/// Opaque execution-context type from vm_core.h
#[repr(C)]
pub struct rb_execution_context_struct {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}
/// Alias for rb_execution_context_struct used by CRuby sometimes
pub type rb_execution_context_t = rb_execution_context_struct;

/// Pointer to an execution context (rb_execution_context_struct)
pub type EcPtr = *const rb_execution_context_struct;

// From method.h
#[repr(C)]
pub struct rb_method_definition_t {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}
type rb_method_definition_struct = rb_method_definition_t;

/// Opaque cfunc type from method.h
#[repr(C)]
pub struct rb_method_cfunc_t {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}

/// Opaque call-cache type from vm_callinfo.h
#[repr(C)]
pub struct rb_callcache {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}

/// Pointer to a control frame pointer (CFP)
pub type CfpPtr = *mut rb_control_frame_struct;

/// Opaque struct from vm_core.h
#[repr(C)]
pub struct rb_cref_t {
    _data: [u8; 0],
    _marker: core::marker::PhantomData<(*mut u8, core::marker::PhantomPinned)>,
}

#[derive(PartialEq)]
pub enum ClassRelationship {
    Subclass,
    Superclass,
    NoRelation,
}

/// A print adapator for debug info about a [VALUE]. Includes info
/// the GC knows about the handle. Example: `println!("{}", value.obj_info());`.
pub struct ObjInfoPrinter(VALUE);

impl Display for ObjInfoPrinter {
    fn fmt(&self, f: &mut Formatter<'_>) -> std::fmt::Result {
        use std::mem::MaybeUninit;
        const BUFFER_SIZE: usize = 0x100;
        let mut buffer: MaybeUninit<[c_char; BUFFER_SIZE]> = MaybeUninit::uninit();
        let info = unsafe {
            rb_raw_obj_info(buffer.as_mut_ptr().cast(), BUFFER_SIZE, self.0);
            CStr::from_ptr(buffer.as_ptr().cast()).to_string_lossy()
        };
        write!(f, "{info}")
    }
}

impl VALUE {
    /// Get a printer for raw debug info from `rb_obj_info()` about the value.
    pub fn obj_info(self) -> ObjInfoPrinter {
        ObjInfoPrinter(self)
    }

    /// Return whether the value is truthy or falsy in Ruby -- only nil and false are falsy.
    pub fn test(self) -> bool {
        let VALUE(cval) = self;
        let VALUE(qnilval) = Qnil;
        (cval & !qnilval) != 0
    }

    /// Return true if the number is an immediate integer, flonum or static symbol
    fn immediate_p(self) -> bool {
        let VALUE(cval) = self;
        let mask = RUBY_IMMEDIATE_MASK as usize;
        (cval & mask) != 0
    }

    /// Return true if the value is a Ruby immediate integer, flonum, static symbol, nil or false
    pub fn special_const_p(self) -> bool {
        self.immediate_p() || !self.test()
    }

    /// Return true if the value is a heap object
    pub fn heap_object_p(self) -> bool {
        !self.special_const_p()
    }

    /// Shareability between ractors. `RB_OBJ_SHAREABLE_P()`.
    pub fn shareable_p(self) -> bool {
        (self.builtin_flags() & RUBY_FL_SHAREABLE as usize) != 0
    }

    /// Return true if the value is a Ruby Fixnum (immediate-size integer)
    pub fn fixnum_p(self) -> bool {
        let VALUE(cval) = self;
        let flag = RUBY_FIXNUM_FLAG as usize;
        (cval & flag) == flag
    }

    /// Return true if the value is an immediate Ruby floating-point number (flonum)
    pub fn flonum_p(self) -> bool {
        let VALUE(cval) = self;
        let mask = RUBY_FLONUM_MASK as usize;
        let flag = RUBY_FLONUM_FLAG as usize;
        (cval & mask) == flag
    }

    /// Return true if the value is a Ruby symbol (RB_SYMBOL_P)
    pub fn symbol_p(self) -> bool {
        self.static_sym_p() || self.dynamic_sym_p()
    }

    pub fn instance_can_have_singleton_class(self) -> bool {
        if self == unsafe { rb_cInteger } || self == unsafe { rb_cFloat } ||
            self == unsafe { rb_cSymbol } || self == unsafe { rb_cNilClass } ||
            self == unsafe { rb_cTrueClass } || self == unsafe { rb_cFalseClass } {

            return false
        }
        true
    }

    /// A metaclass is the singleton class of an object that is a `Module`.
    /// This is internal terminology from `class.c`.
    pub fn is_metaclass(self) -> bool {
        unsafe {
            if RB_TYPE_P(self, RUBY_T_CLASS) && rb_zjit_singleton_class_p(self) {
                let attached = rb_class_attached_object(self);
                RB_TYPE_P(attached, RUBY_T_CLASS) || RB_TYPE_P(attached, RUBY_T_MODULE)
            } else {
                false
            }
        }
    }

    pub fn is_singleton_class(self) -> bool {
        // TODO(alan): clean up one of double check on T_CLASS
        unsafe { RB_TYPE_P(self, RUBY_T_CLASS) && rb_zjit_singleton_class_p(self) }
    }

    /// Return true for a static (non-heap) Ruby symbol (RB_STATIC_SYM_P)
    pub fn static_sym_p(self) -> bool {
        let VALUE(cval) = self;
        let flag = RUBY_SYMBOL_FLAG as usize;
        (cval & 0xff) == flag
    }

    /// Return true for a dynamic Ruby symbol (RB_DYNAMIC_SYM_P)
    fn dynamic_sym_p(self) -> bool {
        if self.special_const_p() {
            false
        } else {
            self.builtin_type() == RUBY_T_SYMBOL
        }
    }

    /// Returns true if the value is T_HASH
    pub fn hash_p(self) -> bool {
        !self.special_const_p() && self.builtin_type() == RUBY_T_HASH
    }

    /// Returns true or false depending on whether the value is nil
    pub fn nil_p(self) -> bool {
        self == Qnil
    }

    pub fn string_p(self) -> bool {
        self.class_of() == unsafe { rb_cString }
    }

    /// Read the flags bits from the RBasic object, then return a Ruby type enum (e.g. RUBY_T_ARRAY)
    pub fn builtin_type(self) -> ruby_value_type {
        (self.builtin_flags() & (RUBY_T_MASK as usize)) as ruby_value_type
    }

    pub fn builtin_flags(self) -> usize {
        assert!(!self.special_const_p());

        let VALUE(cval) = self;
        let rbasic_ptr = cval as *const RBasic;
        let flags_bits: usize = unsafe { (*rbasic_ptr).flags }.as_usize();
        flags_bits
    }

    pub fn class_of(self) -> VALUE {
        if !self.special_const_p() {
            let builtin_type = self.builtin_type();
            assert!(
                builtin_type != RUBY_T_NONE && builtin_type != RUBY_T_MOVED,
                "ZJIT saw a dead object. T_type={builtin_type}, {}",
                self.obj_info()
            );
        }

        unsafe { rb_yarv_class_of(self) }
    }

    /// Check if `self` is a subclass of `other`. Assumes both `self` and `other` are class
    /// objects. Returns [`ClassRelationship::Subclass`] if `self <= other`,
    /// [`ClassRelationship::Superclass`] if `other < self`, and [`ClassRelationship::NoRelation`]
    /// otherwise.
    pub fn is_subclass_of(self, other: VALUE) -> ClassRelationship {
        assert!(unsafe { RB_TYPE_P(self, RUBY_T_CLASS) });
        assert!(unsafe { RB_TYPE_P(other, RUBY_T_CLASS) });
        match unsafe { rb_class_inherited_p(self, other) } {
            Qtrue => ClassRelationship::Subclass,
            Qfalse => ClassRelationship::Superclass,
            Qnil => ClassRelationship::NoRelation,
            // The API specifies that it will return Qnil in this case
            _ => panic!("Unexpected return value from rb_class_inherited_p"),
        }
    }

    /// Borrow the string contents of `self`. Rust unsafe because of possible mutation and GC
    /// interactions.
    pub unsafe fn as_rstring_byte_slice<'a>(self) -> Option<&'a [u8]> {
        if !unsafe { RB_TYPE_P(self, RUBY_T_STRING) } {
            None
        } else {
            let str_ptr = unsafe { rb_RSTRING_PTR(self) } as *const u8;
            let str_len: usize = unsafe { rb_RSTRING_LEN(self) }.try_into().ok()?;
            Some(unsafe { std::slice::from_raw_parts(str_ptr, str_len) })
        }
    }

    pub fn is_frozen(self) -> bool {
        unsafe { rb_obj_frozen_p(self) != VALUE(0) }
    }

    pub fn shape_id_of(self) -> ShapeId {
        if self.special_const_p() {
            INVALID_SHAPE_ID
        } else {
            ShapeId(unsafe { rb_obj_shape_id(self) })
        }
    }

    pub fn layout(self) ->  ShapeLayout {
        self.shape_id_of().layout()
    }

    pub fn struct_embedded_p(self) -> bool {
        unsafe {
            RB_TYPE_P(self, RUBY_T_STRUCT) &&
            FL_TEST_RAW(self, VALUE(RSTRUCT_EMBED_LEN_MASK)) != VALUE(0)
        }
    }

    pub fn as_fixnum(self) -> i64 {
        assert!(self.fixnum_p());
        (self.0 as i64) >> 1
    }

    pub fn as_isize(self) -> isize {
        let VALUE(is) = self;
        is as isize
    }

    pub fn as_i32(self) -> i32 {
        self.as_i64().try_into().unwrap()
    }

    pub fn as_u32(self) -> u32 {
        let VALUE(i) = self;
        i.try_into().unwrap()
    }

    pub fn as_i64(self) -> i64 {
        let VALUE(i) = self;
        i as i64
    }

    pub fn as_u64(self) -> u64 {
        let VALUE(i) = self;
        i.try_into().unwrap()
    }

    pub const fn as_usize(self) -> usize {
        let VALUE(us) = self;
        us
    }

    pub fn as_ptr<T>(self) -> *const T {
        let VALUE(us) = self;
        us as *const T
    }

    pub fn as_mut_ptr<T>(self) -> *mut T {
        let VALUE(us) = self;
        us as *mut T
    }

    /// For working with opaque pointers and encoding null check.
    /// Similar to [std::ptr::NonNull], but for `*const T`. `NonNull<T>`
    /// is for `*mut T` while our C functions are setup to use `*const T`.
    /// Casting from `NonNull<T>` to `*const T` is too noisy.
    pub fn as_optional_ptr<T>(self) -> Option<*const T> {
        let ptr: *const T = self.as_ptr();

        if ptr.is_null() {
            None
        } else {
            Some(ptr)
        }
    }

    /// Assert that `self` is an iseq in debug builds
    pub fn as_iseq(self) -> IseqPtr {
        let ptr: IseqPtr = self.as_ptr();

        #[cfg(debug_assertions)]
        if !ptr.is_null() {
            unsafe { rb_assert_iseq_handle(self) }
        }

        ptr
    }

    pub fn cme_p(self) -> bool {
        if self == VALUE(0) { return false; }
        unsafe { rb_IMEMO_TYPE_P(self, imemo_ment) == 1 }
    }

    /// Return true if `self` is an ISEQ (`imemo_iseq`)
    pub fn iseq_p(self) -> bool {
        if self == VALUE(0) { return false; }
        unsafe { rb_IMEMO_TYPE_P(self, imemo_iseq) == 1 }
    }

    /// Assert that `self` is a method entry in debug builds
    pub fn as_cme(self) -> *const rb_callable_method_entry_t {
        let ptr: *const rb_callable_method_entry_t = self.as_ptr();

        #[cfg(debug_assertions)]
        if !ptr.is_null() {
            unsafe { rb_assert_cme_handle(self) }
        }

        ptr
    }

    pub const fn fixnum_from_usize(item: usize) -> Self {
        assert!(item <= (RUBY_FIXNUM_MAX as usize)); // An unsigned will always be greater than RUBY_FIXNUM_MIN
        let k: usize = item.wrapping_add(item.wrapping_add(1));
        VALUE(k)
    }

    pub const fn fixnum_from_isize(item: isize) -> Self {
        assert!(item >= RUBY_FIXNUM_MIN);
        assert!(item <= RUBY_FIXNUM_MAX);
        let k: isize = item.wrapping_add(item.wrapping_add(1));
        VALUE(k as usize)
    }

    /// Call the write barrier after separately writing val to self.
    pub fn write_barrier(self, val: VALUE) {
        // rb_gc_writebarrier() asserts it is not called with a special constant
        if !val.special_const_p() {
            unsafe { rb_gc_writebarrier(self, val) };
        }
    }
}

pub type IseqParameters = rb_iseq_parameters;

/// How a block iseq refers to a variable in an enclosing scope, as found by
/// `rb_iseq_outer_variables()`, which also looks into nested blocks and backs
/// `Ractor.shareable_proc`'s isolation checks.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OuterLocalAccess {
    /// The variable is read but never assigned to.
    ReadOnly,
    /// The variable is assigned to and maybe also read.
    ReadWrite,
}

/// Table returned by `rb_iseq_outer_variables()`, which describes
/// how a block iseq refers to a variable in an enclosing scope.
pub struct OuterVariables(rb_id_table);

impl Drop for OuterVariables {
    fn drop(&mut self) {
        unsafe { rb_id_table_free_items(&mut self.0) };
    }
}

impl OuterVariables {
    /// Look up how the enclosing-scope local `id` is accessed by the iseq (or any
    /// iseq nested within it). Returns `None` when the variable isn't referenced.
    pub fn local_access(&self, id: ID) -> Option<OuterLocalAccess> {
        let mut write = VALUE(0);
        // rb_id_table_lookup() takes a mutable pointer but doesn't write through it.
        let table = (&raw const self.0).cast_mut();
        // Non-zero return means there's a table entry, i.e. the variable is referenced.
        if unsafe { rb_id_table_lookup(table, id, &mut write) } == 0 {
            return None;
        }
        // Non-zero means write
        Some(if write != VALUE(0) { OuterLocalAccess::ReadWrite } else { OuterLocalAccess::ReadOnly })
    }
}

/// Extension trait to enable method calls on [`IseqPtr`]
pub trait IseqAccess {
    unsafe fn params(self) -> IseqParameters;
    unsafe fn opt_table_slice(self) -> &'static [VALUE];
    unsafe fn outer_variables(self) -> OuterVariables;
}

impl IseqAccess for IseqPtr {
    /// Get a description of the ISEQ's signature. Analogous to `ISEQ_BODY(iseq)->param` in C.
    unsafe fn params(self) -> IseqParameters {
        unsafe { rb_zjit_iseq_params(self) }
    }

    /// The `opt_table` is a mapping where `opt_table[number_of_optional_parameters_filled]`
    /// gives the YARV entry point of ISeq as an index of the iseq_encoded array.
    /// This method gives over the table that additionally works when `opt_num==0`,
    /// when the table is stored as `NULL` and implicit.
    /// The table stores the indexes as raw VALUE integers; they are not tagged as fixnum.
    /// The slice is only valid while the ISEQ is alive.
    unsafe fn opt_table_slice(self) -> &'static [VALUE] {
        let opt_num: usize = unsafe { rb_get_iseq_body_param_opt_num(self) }.try_into().expect("ISeq opt_num should always >=0");
        if opt_num > 0 {
            // The table has size=opt_num+1 because opt_table[opt_num] is valid (all optionals filled)
            unsafe { std::slice::from_raw_parts(rb_get_iseq_body_param_opt_table(self), opt_num + 1) }
        } else {
            // The ISeq entry point is index 0 when there are no optional parameters
            &[VALUE(0)]
        }
    }

    /// Scan the iseq and its children for outer variable accesses. See [`OuterVariables`].
    unsafe fn outer_variables(self) -> OuterVariables {
        OuterVariables(unsafe { rb_iseq_outer_variables(self) })
    }
}

impl IseqParameters {
    /// `iseq_param_rest_start(const struct rb_iseq_constant_body *body)`.
    pub fn rest_start(&self) -> i32 {
        self.lead_num + self.opt_num
    }

    /// `iseq_param_post_start(const struct rb_iseq_constant_body *body)`.
    pub fn post_start(&self) -> i32 {
        self.rest_start() + self.flags.has_rest() as i32
    }
}

impl Debug for VALUE {
    fn fmt(&self, f: &mut Formatter<'_>) -> std::fmt::Result {
        // Only use rb_obj_info() when {:#?} since it dereferences the pointer so carries some risk.
        if f.alternate() {
            write!(f, "VALUE({})", self.obj_info())
        } else {
            write!(f, "VALUE(0x{:x})", self.0)
        }
    }
}

impl From<IseqPtr> for VALUE {
    /// For `.into()` convenience
    fn from(iseq: IseqPtr) -> Self {
        VALUE(iseq as usize)
    }
}

impl From<*const rb_callable_method_entry_t> for VALUE {
    /// For `.into()` convenience
    fn from(cme: *const rb_callable_method_entry_t) -> Self {
        VALUE(cme as usize)
    }
}

impl From<*const rb_callinfo> for VALUE {
    fn from(ci: *const rb_callinfo) -> Self {
        VALUE(ci as usize)
    }
}

impl From<NonNull<rb_cref_t>> for VALUE {
    fn from(cref: NonNull<rb_cref_t>) -> Self {
        VALUE(cref.as_ptr() as usize)
    }
}

impl From<&str> for VALUE {
    fn from(value: &str) -> Self {
        rust_str_to_ruby(value)
    }
}

impl From<String> for VALUE {
    fn from(value: String) -> Self {
        rust_str_to_ruby(&value)
    }
}

impl From<VALUE> for u64 {
    fn from(value: VALUE) -> Self {
        let VALUE(uimm) = value;
        uimm as u64
    }
}

impl From<VALUE> for i64 {
    fn from(value: VALUE) -> Self {
        let VALUE(uimm) = value;
        assert!(uimm <= (i64::MAX as usize));
        uimm as i64
    }
}

impl From<VALUE> for i32 {
    fn from(value: VALUE) -> Self {
        let VALUE(uimm) = value;
        assert!(uimm <= (i32::MAX as usize));
        uimm.try_into().unwrap()
    }
}

impl From<VALUE> for u16 {
    fn from(value: VALUE) -> Self {
        let VALUE(uimm) = value;
        uimm.try_into().unwrap()
    }
}

impl ID {
    // Get a debug representation of the contents of the ID. Since `str` is UTF-8
    // and IDs have encodings that are not, this is a lossy representation.
    pub fn contents_lossy(&self) -> std::borrow::Cow<'_, str> {
        use std::borrow::Cow;
        if self.0 == 0 {
            Cow::Borrowed("ID(0)")
        } else {
            // Get the contents as a byte slice. IDs can have internal NUL bytes so rb_id2name,
            // which returns a C string is more lossy than this approach.
            let contents = unsafe { rb_id2str(*self) };
            if contents == Qfalse {
                Cow::Borrowed("ID(0)")
            } else {
                let slice = unsafe { contents.as_rstring_byte_slice() }
                    .expect("rb_id2str() returned truthy non-string");
                String::from_utf8_lossy(slice)
            }
        }
    }
}

impl Display for ID {
    fn fmt(&self, f: &mut Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.contents_lossy())
    }
}

/// Produce a Ruby string from a Rust string slice
pub fn rust_str_to_ruby(str: &str) -> VALUE {
    unsafe { rb_utf8_str_new(str.as_ptr() as *const _, str.len() as i64) }
}

/// Produce a Ruby ID from a Rust string slice
pub fn rust_str_to_id(str: &str) -> ID {
    let c_str = CString::new(str).unwrap();
    let c_ptr: *const c_char = c_str.as_ptr();
    unsafe { rb_intern(c_ptr) }
}

/// Produce a Ruby symbol from a Rust string slice
pub fn rust_str_to_sym(str: &str) -> VALUE {
    let id = rust_str_to_id(str);
    unsafe { rb_id2sym(id) }
}

/// Produce an owned Rust String from a C char pointer
pub fn cstr_to_rust_string(c_char_ptr: *const c_char) -> Option<String> {
    assert!(!c_char_ptr.is_null());

    let c_str: &CStr = unsafe { CStr::from_ptr(c_char_ptr) };

    match c_str.to_str() {
        Ok(rust_str) => Some(rust_str.to_string()),
        Err(_) => None
    }
}

pub fn const_path_ids(const_path: rb_const_path_t) -> impl Iterator<Item = ID> {
    (0..)
        .map(move |idx| unsafe { rb_jit_const_path_aref(const_path, idx) })
        .take_while(|id| id.0 != 0)
}

pub fn const_path_absolute_p(const_path: rb_const_path_t) -> bool {
    unsafe { rb_jit_const_path_absolute_p(const_path) }
}

pub fn iseq_name(iseq: IseqPtr) -> String {
    if iseq.is_null() {
        return "<NULL>".to_string();
    }
    let iseq_label = unsafe { rb_iseq_label(iseq) };
    if iseq_label == Qnil {
        "None".to_string()
    } else {
        ruby_str_to_rust_string(iseq_label)
    }
}

// Equivalent of get_lvar_level() in compile.c
pub fn get_lvar_level(mut iseq: IseqPtr) -> u32 {
    let local_iseq = unsafe { rb_get_iseq_body_local_iseq(iseq) };
    let mut level = 0;
    while iseq != local_iseq {
        iseq = unsafe { rb_get_iseq_body_parent_iseq(iseq) };
        level += 1;
    }

    level
}

// Location is the file defining the method, colon, method name.
// Filenames are sometimes internal strings supplied to eval,
// so be careful with them.
pub fn iseq_get_location(iseq: IseqPtr, pos: u32) -> String {
    let iseq_path = unsafe { rb_iseq_path(iseq) };
    let iseq_lineno = unsafe { rb_iseq_line_no(iseq, pos as usize) };

    let mut s = iseq_name(iseq);
    s.push('@');
    if iseq_path == Qnil {
        s.push_str("None");
    } else {
        s.push_str(&ruby_str_to_rust_string(iseq_path));
    }
    s.push(':');
    s.push_str(&iseq_lineno.to_string());
    s
}

pub fn ruby_str_to_rust_string_result(v: VALUE) -> Result<String, std::string::FromUtf8Error> {
    let str_ptr = unsafe { rb_RSTRING_PTR(v) } as *mut u8;
    let str_len: usize = unsafe { rb_RSTRING_LEN(v) }.try_into().unwrap();
    let str_slice: &[u8] = unsafe { std::slice::from_raw_parts(str_ptr, str_len) };
    String::from_utf8(str_slice.to_vec())
}

// Convert a CRuby UTF-8-encoded RSTRING into a Rust string.
// This should work fine on ASCII strings and anything else
// that is considered legal UTF-8, including embedded nulls.
pub fn ruby_str_to_rust_string(v: VALUE) -> String {
    ruby_str_to_rust_string_result(v).unwrap_or_default()
}

pub fn ruby_sym_to_rust_string(v: VALUE) -> String {
    let ruby_str = unsafe { rb_sym2str(v) };
    ruby_str_to_rust_string(ruby_str)
}

pub fn ruby_call_method_id(cd: *const rb_call_data) -> ID {
    let call_info = unsafe { (*cd).ci };
    unsafe { rb_vm_ci_mid(call_info) }
}

pub fn ruby_call_method_name(cd: *const rb_call_data) -> String {
    let mid = ruby_call_method_id(cd);
    mid.contents_lossy().to_string()
}

/// A location in Rust code for integrating with debugging facilities defined in C.
/// Use the [src_loc!] macro to crate an instance.
pub struct SourceLocation {
    pub file: &'static CStr,
    pub line: c_int,
}

impl Debug for SourceLocation {
    fn fmt(&self, f: &mut Formatter<'_>) -> std::fmt::Result {
        f.write_fmt(format_args!("{}:{}", self.file.to_string_lossy(), self.line))
    }
}

/// Make a [SourceLocation] at the current spot.
macro_rules! src_loc {
    () => {
        {
            // Nul-terminated string with static lifetime, make a CStr out of it safely.
            let file: &'static str = concat!(file!(), '\0');
            $crate::cruby::SourceLocation {
                file: unsafe { std::ffi::CStr::from_ptr(file.as_ptr().cast()) },
                line: line!().try_into().unwrap(),
            }
        }
    };
}

pub(crate) use src_loc;

/// Acquire the VM lock, make sure all other Ruby threads are asleep then run
/// some code while holding the lock. Returns whatever `func` returns.
/// Use with [src_loc!].
///
/// Required for code patching in the presence of ractors.
pub fn with_vm_lock<F, R>(loc: SourceLocation, func: F) -> R
where
    F: FnOnce() -> R + UnwindSafe,
{
    with_vm_lock_impl(loc, true, func)
}

/// Like [with_vm_lock], but leaves the GC enabled. `func` must not allocate on the Ruby heap.
pub fn with_vm_lock_no_gc_disable<F, R>(loc: SourceLocation, func: F) -> R
where
    F: FnOnce() -> R + UnwindSafe,
{
    with_vm_lock_impl(loc, false, func)
}

fn with_vm_lock_impl<F, R>(loc: SourceLocation, disable_gc: bool, func: F) -> R
where
    F: FnOnce() -> R + UnwindSafe,
{
    let file = loc.file.as_ptr();
    let line = loc.line;
    let mut recursive_lock_level: c_uint = 0;

    unsafe { rb_jit_vm_lock_then_barrier(&mut recursive_lock_level, file, line) };
    // Ensure GC is off while we have the VM lock because:
    //   1. We create many transient Rust collections that hold VALUEs during compilation.
    //      It's extremely tricky to properly marked and reference update these, not to
    //      mention the overhead and ergonomics issues.
    //   2. If we yield to the GC while compiling, it re-enters our mark and update functions.
    //      This breaks `&mut` exclusivity since mark functions derive fresh `&mut` from statics
    //      while there is a stack frame below it that has an overlapping `&mut`. That's UB.
    let gc_disabled_pre_call = !disable_gc || unsafe { rb_gc_disable() }.test();

    #[cfg(debug_assertions)]
    let gc_count = (!disable_gc).then(|| unsafe { rb_gc_count() });

    let ret = match catch_unwind(func) {
        Ok(result) => result,
        Err(_) => {
            // Theoretically we can recover from some of these panics,
            // but it's too late if the unwind reaches here.

            let _ = catch_unwind(|| {
                // IO functions can panic too.
                eprintln!(
                    "ZJIT panicked while holding VM lock acquired at {}:{}. Aborting...",
                    loc.file.to_string_lossy(),
                    line,
                );
            });
            std::process::abort();
        }
    };

    #[cfg(debug_assertions)]
    let gc_count_after = (!disable_gc).then(|| unsafe { rb_gc_count() });

    unsafe {
        if !gc_disabled_pre_call {
            rb_gc_enable();
        }
        rb_jit_vm_unlock(&mut recursive_lock_level, file, line);
    };

    #[cfg(debug_assertions)]
    if let (Some(before), Some(after)) = (gc_count, gc_count_after) {
        assert_eq!(before, after, "GC must not run in with_vm_lock_no_gc_disable at {loc:?}");
    }

    ret
}

/// The VM lock held while running [with_vm_lock_lazy_barrier]'s closure.
pub struct VmLock {
    barrier: bool,
    gc_disabled: bool,
    gc_was_disabled: bool,
    #[cfg(debug_assertions)]
    gc_count: usize,
}

impl VmLock {
    #[cfg(debug_assertions)]
    fn assert_no_gc(&self, msg: &str) {
        assert_eq!(self.gc_count, unsafe { rb_gc_count() }, "{msg}");
    }

    #[cfg(not(debug_assertions))]
    fn assert_no_gc(&self, _msg: &str) {}

    #[cfg(debug_assertions)]
    fn reset_gc_count(&mut self) {
        self.gc_count = unsafe { rb_gc_count() };
    }

    #[cfg(not(debug_assertions))]
    fn reset_gc_count(&mut self) {}

    /// Return true if [VmLock::barrier] has already been taken under this lock.
    pub fn has_barrier(&self) -> bool {
        self.barrier
    }

    /// Stop other Ractors so code can be patched or classes read safely. Releases the VM lock
    /// while waiting for them, so recheck anything read under it before this call.
    pub fn barrier(&mut self) {
        if !self.barrier {
            self.assert_no_gc("GC must not run under VM lock before barrier");
            unsafe { rb_vm_barrier() };
            self.barrier = true;
            self.reset_gc_count();
        }
    }

    /// Disable GC until the VM lock is released, as [with_vm_lock] does.
    /// Disabling GC finishes lazy sweeping, so call only when compiling or allocating Ruby objects.
    pub fn disable_gc(&mut self) {
        if !self.gc_disabled {
            self.gc_was_disabled = unsafe { rb_gc_disable() }.test();
            self.gc_disabled = true;
        }
    }

    /// Stop other Ractors and disable GC, as [with_vm_lock] does.
    pub fn barrier_and_disable_gc(&mut self) {
        self.barrier();
        self.disable_gc();
    }
}

/// Acquire the VM lock without stopping other Ractors and run `func`. Enough to read or
/// update [crate::invariants::Invariants], whose writers all hold the VM lock; `func` must
/// call [VmLock::barrier] before patching code, and [VmLock::disable_gc] (or
/// [VmLock::barrier_and_disable_gc]) before compiling or allocating Ruby objects.
pub fn with_vm_lock_lazy_barrier<F, R>(loc: SourceLocation, func: F) -> R
where
    F: FnOnce(&mut VmLock) -> R,
{
    let file = loc.file.as_ptr();
    let line = loc.line;
    let mut recursive_lock_level: c_uint = 0;

    unsafe { rb_jit_vm_lock(&mut recursive_lock_level, file, line) };
    let mut lock = VmLock {
        barrier: false,
        gc_disabled: false,
        gc_was_disabled: false,
        #[cfg(debug_assertions)]
        gc_count: unsafe { rb_gc_count() },
    };

    let ret = match catch_unwind(AssertUnwindSafe(|| func(&mut lock))) {
        Ok(result) => result,
        Err(_) => {
            // Theoretically we can recover from some of these panics,
            // but it's too late if the unwind reaches here.

            let _ = catch_unwind(|| {
                // IO functions can panic too.
                eprintln!(
                    "ZJIT panicked while holding VM lock acquired at {}:{}. Aborting...",
                    loc.file.to_string_lossy(),
                    line,
                );
            });
            std::process::abort();
        }
    };

    #[cfg(debug_assertions)]
    let gc_count_after = unsafe { rb_gc_count() };

    unsafe {
        if lock.gc_disabled && !lock.gc_was_disabled {
            rb_gc_enable();
        }
        rb_jit_vm_unlock(&mut recursive_lock_level, file, line);
    }

    #[cfg(debug_assertions)]
    assert_eq!(lock.gc_count, gc_count_after, "GC must not run in with_vm_lock_lazy_barrier at {loc:?}");

    ret
}

/// At the moment, we abort in all cases we panic.
/// To aid with getting diagnostics in the wild without requiring people to set
/// RUST_BACKTRACE=1, register a panic hook that crash using rb_bug() for release builds.
/// rb_bug() might not be as good at printing a call trace as Rust's stdlib, but
/// it dumps some other info that might be relevant.
///
/// In case we want to start doing fancier exception handling with panic=unwind,
/// we can revisit this later. For now, this helps to get us good bug reports.
pub fn rb_bug_panic_hook() {
    use std::env;
    use std::panic;
    use std::io::{stderr, Write};

    // Probably the default hook. We do this very early during process boot.
    let previous_hook = panic::take_hook();

    panic::set_hook(Box::new(move |panic_info| {
        // Not using `eprintln` to avoid double panic.
        let _ = stderr().write_all(b"ruby: ZJIT has panicked. More info to follow...\n");

        // Always show a Rust backtrace for release builds.
        // You should set RUST_BACKTRACE=1 for dev builds.
        let release_build = cfg!(not(debug_assertions));
        if release_build {
            unsafe { env::set_var("RUST_BACKTRACE", "1"); }
        }
        previous_hook(panic_info);

        // Dump information about the interpreter for release builds.
        // You may also use ZJIT_RB_BUG=1 to trigger this on dev builds.
        if release_build || env::var("ZJIT_RB_BUG").is_ok() {
            // Abort with rb_bug(). It has a length limit on the message.
            let panic_message = &format!("{panic_info}")[..];
            let len = std::cmp::min(0x100, panic_message.len()) as c_int;
            unsafe { rb_bug(b"ZJIT: %*s\0".as_ref().as_ptr() as *const c_char, len, panic_message.as_ptr()); }
        } else {
            eprintln!("note: run with `ZJIT_RB_BUG=1` environment variable to display a Ruby backtrace");
        }
    }));
}

// Non-idiomatic capitalization for consistency with CRuby code
#[allow(non_upper_case_globals)]
pub const Qfalse: VALUE = VALUE(RUBY_Qfalse as usize);
#[allow(non_upper_case_globals)]
pub const Qnil: VALUE = VALUE(RUBY_Qnil as usize);
#[allow(non_upper_case_globals)]
pub const Qtrue: VALUE = VALUE(RUBY_Qtrue as usize);
#[allow(non_upper_case_globals)]
pub const Qundef: VALUE = VALUE(RUBY_Qundef as usize);

#[allow(unused)]
mod manual_defs {
    use super::*;

    pub const SIZEOF_VALUE: usize = 8;
    pub const BITS_PER_BYTE: usize = 8;
    pub const SIZEOF_VALUE_I32: i32 = SIZEOF_VALUE as i32;
    pub const VALUE_BITS: u8 = BITS_PER_BYTE as u8 * SIZEOF_VALUE as u8;

    pub const RUBY_LONG_MIN: isize = std::os::raw::c_long::MIN as isize;
    pub const RUBY_LONG_MAX: isize = std::os::raw::c_long::MAX as isize;

    pub const RUBY_FIXNUM_MIN: isize = RUBY_LONG_MIN / 2;
    pub const RUBY_FIXNUM_MAX: isize = RUBY_LONG_MAX / 2;

    // From vm_callinfo.h - uses calculation that seems to confuse bindgen
    pub const VM_CALL_ARGS_SIMPLE: u32 = 1 << VM_CALL_ARGS_SIMPLE_bit;
    pub const VM_CALL_ARGS_SPLAT: u32 = 1 << VM_CALL_ARGS_SPLAT_bit;
    pub const VM_CALL_ARGS_SPLAT_MUT: u32 = 1 << VM_CALL_ARGS_SPLAT_MUT_bit;
    pub const VM_CALL_ARGS_BLOCKARG: u32 = 1 << VM_CALL_ARGS_BLOCKARG_bit;
    pub const VM_CALL_FORWARDING: u32 = 1 << VM_CALL_FORWARDING_bit;
    pub const VM_CALL_FCALL: u32 = 1 << VM_CALL_FCALL_bit;
    pub const VM_CALL_KWARG: u32 = 1 << VM_CALL_KWARG_bit;
    pub const VM_CALL_KW_SPLAT: u32 = 1 << VM_CALL_KW_SPLAT_bit;
    pub const VM_CALL_KW_SPLAT_MUT: u32 = 1 << VM_CALL_KW_SPLAT_MUT_bit;
    pub const VM_CALL_TAILCALL: u32 = 1 << VM_CALL_TAILCALL_bit;
    pub const VM_CALL_SUPER : u32 = 1 << VM_CALL_SUPER_bit;
    pub const VM_CALL_ZSUPER : u32 = 1 << VM_CALL_ZSUPER_bit;
    pub const VM_CALL_OPT_SEND : u32 = 1 << VM_CALL_OPT_SEND_bit;

    // We'll need to encode a lot of Ruby struct/field offsets as constants unless we want to
    // redeclare all the Ruby C structs and write our own offsetof macro. For now, we use constants.
    pub const RUBY_OFFSET_RBASIC_FLAGS: i32 = 0; // struct RBasic, field "flags"
    pub const RUBY_OFFSET_RBASIC_KLASS: i32 = 8; // struct RBasic, field "klass"
    pub const RUBY_OFFSET_RARRAY_AS_HEAP_LEN: i32 = 16; // struct RArray, subfield "as.heap.len"
    pub const RUBY_OFFSET_RARRAY_AS_HEAP_PTR: i32 = 32; // struct RArray, subfield "as.heap.ptr"
    pub const RUBY_OFFSET_RARRAY_AS_ARY: i32 = 16; // struct RArray, subfield "as.ary"

    pub const RUBY_OFFSET_RSTRUCT_AS_HEAP_PTR: i32 = 32; // struct RStruct, subfield "as.heap.ptr"
    pub const RUBY_OFFSET_RSTRUCT_FIELDS_OBJ: i32 = 16; // struct RStruct, field "fields_obj"
    pub const RUBY_OFFSET_RSTRUCT_AS_ARY: i32 = 24; // struct RStruct, subfield "as.ary"

    pub const RUBY_OFFSET_RSTRING_AS_HEAP_PTR: i32 = 24; // struct RString, subfield "as.heap.ptr"
    pub const RUBY_OFFSET_RSTRING_AS_ARY: i32 = 24; // struct RString, subfield "as.embed.ary"

    // Constants from rb_control_frame_t vm_core.h
    pub const RUBY_OFFSET_CFP_PC: i32 = 0;
    pub const RUBY_OFFSET_CFP_SP: i32 = 8;
    pub const RUBY_OFFSET_CFP_ISEQ: i32 = 16;
    pub const RUBY_OFFSET_CFP_SELF: i32 = 24;
    pub const RUBY_OFFSET_CFP_EP: i32 = 32;
    pub const RUBY_OFFSET_CFP_BLOCK_CODE: i32 = 40;
    pub const RUBY_OFFSET_CFP_JIT_RETURN: i32 = 48;
    pub const RUBY_SIZEOF_CONTROL_FRAME: usize = 56;

    // Constants from rb_thread_t in vm_core.h
    pub const RUBY_OFFSET_THREAD_SELF: i32 = 16;

    // Constants from iseq_inline_constant_cache (IC) and iseq_inline_constant_cache_entry (ICE) in vm_core.h
    pub const RUBY_OFFSET_IC_ENTRY: i32 = 0;
    pub const RUBY_OFFSET_ICE_VALUE: i32 = 8;

    // IVAR_CACHE_INIT in shape.h
    pub const IVAR_CACHE_INIT: u64 = u64::MAX;
}
pub use manual_defs::*;

#[cfg(test)]
pub mod test_utils {
    use std::{ptr::null, sync::Once};

    use crate::{options::{DEFAULT_CALL_THRESHOLD, rb_zjit_call_threshold, rb_zjit_prepare_options, set_call_threshold}, state::{ZJITState, rb_zjit_compiling_p, rb_zjit_entry}};

    use super::*;

    static RUBY_VM_INIT: Once = Once::new();

    /// Boot and initialize the Ruby VM for Rust testing
    fn boot_rubyvm() {
        // Boot the VM
        unsafe {
            // TODO(alan): this init_stack call is incorrect. It sets the stack bottom, but
            // when we return from this function will be be deeper in the stack.
            // The callback for with_rubyvm() should run on a frame higher than this frame
            // so the GC scans all the VALUEs on the stack.
            // Consequently with_rubyvm() can only be used once per process, i.e. you can't
            // boot and then run a few callbacks, because that risks putting VALUE outside
            // the marked stack memory range.
            //
            // Need to also address the ergnomic issues addressed by
            // <https://github.com/Shopify/zjit/pull/37>, though
            let mut var: VALUE = Qnil;
            ruby_init_stack(&mut var as *mut VALUE as *mut _);
            rb_zjit_prepare_options(); // enable `#with_jit` on builtins
            ruby_init();

            // The default rb_zjit_profile_threshold is too high, so lower it for HIR tests.
            if rb_zjit_call_threshold == DEFAULT_CALL_THRESHOLD {
                set_call_threshold(2);
            }

            // Pass command line options so the VM loads core library methods defined in
            // ruby such as from `kernel.rb`.
            // We drive ZJIT manually in tests, so disable heuristic compilation triggers.
            // (Also, pass this in case we offer a -DFORCE_ENABLE_ZJIT option which turns
            // ZJIT on by default.)
            let cmdline = [c"--disable-all".as_ptr().cast_mut(), c"-e0".as_ptr().cast_mut()];
            let options_ret = ruby_options(2, cmdline.as_ptr().cast_mut());
            assert_ne!(0, ruby_executable_node(options_ret, std::ptr::null_mut()), "command-line parsing failed");

            crate::cruby::ids::init(); // for ID! usages in tests
        }

        // Call ZJIT hooks to install Ruby implementations of builtins like Array#each
        unsafe {
            let zjit = rb_const_get(rb_cRubyVM, rust_str_to_id("ZJIT"));
            rb_funcallv(zjit, rust_str_to_id("call_jit_hooks"), 0, std::ptr::null());
        }

        // Set up globals for convenience
        let zjit_entry = ZJITState::init();

        // Enable zjit_* instructions
        unsafe {
            rb_zjit_entry = zjit_entry;
            rb_zjit_compiling_p = true;
        }
    }

    /// Make sure the Ruby VM is booted and ZJITState is initialized. Test helpers that
    /// touch ZJITState or ZJIT stats before running any Ruby code must call this first.
    pub fn ensure_rubyvm() {
        RUBY_VM_INIT.call_once(boot_rubyvm);
    }

    /// Make sure the Ruby VM is set up and run a given callback with rb_protect()
    pub fn with_rubyvm<T>(mut func: impl FnMut() -> T) -> T {
        ensure_rubyvm();

        // Invoke callback through rb_protect() so exceptions don't crash the process.
        // "Fun" double pointer dance to get a thin function pointer to pass through C
        unsafe extern "C" fn callback_wrapper(data: VALUE) -> VALUE {
            // SAFETY: shorter lifetime than the data local in the caller frame
            let callback: *const *mut dyn FnMut() = std::ptr::with_exposed_provenance_mut(data.0);
            unsafe { (**callback)() };
            Qnil
        }

        // Set up a callback wrapper to store the return value
        let mut result: Option<T> = None;
        let mut func_wrapper = || {
            result.replace(func());
        };
        let data: *mut dyn FnMut() = &raw mut func_wrapper;
        let data: *const *mut dyn FnMut() = &raw const data;
        let mut state: c_int = 0;
        unsafe { super::rb_protect(Some(callback_wrapper), VALUE(data.expose_provenance()), &mut state) };
        if state != 0 {
            unsafe { rb_zjit_print_exception(); }
            assert_eq!(0, state, "Exceptional unwind in callback. Ruby exception?");
        }

        result.expect("Callback did not set result")
    }

    /// Compile an ISeq via `RubyVM::InstructionSequence.compile`.
    pub fn compile_to_iseq(program: &str) -> *const rb_iseq_t {
        with_rubyvm(|| {
            let wrapped_iseq = compile_to_wrapped_iseq(program);
            unsafe { rb_iseqw_to_iseq(wrapped_iseq) }
        })
    }

    pub fn define_class(name: &str, superclass: VALUE) -> VALUE {
        let name = CString::new(name).unwrap();
        unsafe { rb_define_class(name.as_ptr(), superclass) }
    }

    /// Evaluate a given Ruby program
    pub fn eval(program: &str) -> VALUE {
        with_rubyvm(|| {
            let wrapped_iseq = compile_to_wrapped_iseq(&unindent(program, false));
            unsafe { rb_funcallv(wrapped_iseq, ID!(eval), 0, null()) }
        })
    }

    /// Evaluate a given Ruby program with compile options
    pub fn eval_with_options(program: &str, options_expr: &str) -> VALUE {
        with_rubyvm(|| {
            let options = eval(options_expr);
            let wrapped_iseq = compile_to_wrapped_iseq_with_options(&unindent(program, false), options);
            unsafe { rb_funcallv(wrapped_iseq, ID!(eval), 0, null()) }
        })
    }

    /// Get the #inspect of a given Ruby program in Rust string
    pub fn inspect(program: &str) -> String {
        let inspect = format!("({program}).inspect");
        ruby_str_to_rust_string(eval(&inspect))
    }

    /// Like inspect, but also asserts that all compilations triggered by this program succeed.
    #[track_caller]
    pub fn assert_compiles_allowing_exits(program: &str) -> String {
        use crate::state::ZJITState;
        ensure_rubyvm(); // ZJITState is not available until the VM is booted
        ZJITState::enable_assert_compiles();
        let result = inspect(program);
        ZJITState::disable_assert_compiles();
        assert_side_exit_count_matches_exit_counters();
        result
    }

    /// Assert that side_exit_count, which is counted by materialize_exit_trampoline, increased
    /// by the same amount as the per-reason exit counters.
    #[track_caller]
    pub fn assert_side_exit_count_matches_exit_counters() {
        let exits = crate::stats::total_exit_count();
        let side_exit_count = crate::state::ZJITState::get_counters().side_exit_count;
        assert_eq!(exits, side_exit_count, "side_exit_count should match the sum of exit counters");
    }

    /// Like inspect, but also asserts that all compilations triggered by this program succeed and
    /// no side exits occurr during the program.
    #[track_caller]
    pub fn assert_compiles(program: &str) -> String {
        use crate::state::ZJITState;
        fn non_entry_point_side_exit_count() -> u64 {
            let counters = ZJITState::get_counters();
            counters.side_exit_count
        }
        ensure_rubyvm(); // ZJITState is not available until the VM is booted
        let side_exit_count_before = ZJITState::get_counters().side_exit_count;
        ZJITState::enable_assert_compiles();
        let result = inspect(program);
        ZJITState::disable_assert_compiles();
        assert_eq!(side_exit_count_before, ZJITState::get_counters().side_exit_count, "Program side-exited");
        result
    }

    /// Get IseqPtr for a specified method
    pub fn get_method_iseq(recv: &str, name: &str) -> *const rb_iseq_t {
        get_proc_iseq(&format!("{}.method(:{})", recv, name))
    }

    /// Get IseqPtr for a specified instance method
    pub fn get_instance_method_iseq(recv: &str, name: &str) -> *const rb_iseq_t {
        get_proc_iseq(&format!("{}.instance_method(:{})", recv, name))
    }

    /// Get IseqPtr for a specified Proc object
    pub fn get_proc_iseq(obj: &str) -> *const rb_iseq_t {
        let wrapped_iseq = eval(&format!("RubyVM::InstructionSequence.of({obj})"));
        unsafe { rb_iseqw_to_iseq(wrapped_iseq) }
    }

    /// Remove the minimum indent from every line, skipping the first and last lines if `trim_lines`.
    pub fn unindent(string: &str, trim_lines: bool) -> String {
        // Break up a string into multiple lines
        let mut lines: Vec<String> = string.split_inclusive("\n").map(|s| s.to_string()).collect();
        if trim_lines { // raw string literals come with extra lines
            lines.remove(0);
            lines.remove(lines.len() - 1);
        }

        // Count the minimum number of spaces
        let spaces = lines.iter().filter_map(|line| {
            for (i, ch) in line.as_bytes().iter().enumerate() {
                if *ch != b' ' {
                    return Some(i);
                }
            }
            None
        }).min().unwrap_or(0);

        // Join lines, removing spaces
        let mut unindented: Vec<u8> = vec![];
        for line in lines.iter() {
            if line.len() > spaces {
                unindented.extend_from_slice(&line.as_bytes()[spaces..]);
            } else {
                unindented.extend_from_slice(line.as_bytes());
            }
        }
        String::from_utf8(unindented).unwrap()
    }

    /// Compile a program into a RubyVM::InstructionSequence object
    fn compile_to_wrapped_iseq(program: &str) -> VALUE {
        compile_to_wrapped_iseq_with_options(program, Qnil)
    }

    fn compile_to_wrapped_iseq_with_options(program: &str, options: VALUE) -> VALUE {
        let bytes = program.as_bytes().as_ptr() as *const c_char;
        unsafe {
            let program_str = rb_utf8_str_new(bytes, program.len().try_into().unwrap());
            let args = [program_str, Qnil, Qnil, VALUE(1_usize.wrapping_shl(1) | 1), options];
            rb_funcallv(rb_cISeq, ID!(compile), args.len() as c_int, args.as_ptr())
        }
    }

    #[test]
    fn boot_vm() {
        // Test that we loaded kernel.rb and have Kernel#class
        eval("1.class");
    }

    #[test]
    #[should_panic]
    fn ruby_exception_causes_panic() {
        eval("raise");
    }

    #[test]
    fn value_from_fixnum_in_range() {
        assert_eq!(VALUE::fixnum_from_usize(2), VALUE(5));
        assert_eq!(VALUE::fixnum_from_usize(0), VALUE(1));
        assert_eq!(VALUE::fixnum_from_isize(-1), VALUE(0xffffffffffffffff));
        assert_eq!(VALUE::fixnum_from_isize(-2), VALUE(0xfffffffffffffffd));
        assert_eq!(VALUE::fixnum_from_usize(RUBY_FIXNUM_MAX as usize), VALUE(0x7fffffffffffffff));
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MAX), VALUE(0x7fffffffffffffff));
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MIN), VALUE(0x8000000000000001));
    }

    #[test]
    fn value_as_fixnum() {
        assert_eq!(VALUE::fixnum_from_usize(2).as_fixnum(), 2);
        assert_eq!(VALUE::fixnum_from_usize(0).as_fixnum(), 0);
        assert_eq!(VALUE::fixnum_from_isize(-1).as_fixnum(), -1);
        assert_eq!(VALUE::fixnum_from_isize(-2).as_fixnum(), -2);
        assert_eq!(VALUE::fixnum_from_usize(RUBY_FIXNUM_MAX as usize).as_fixnum(), RUBY_FIXNUM_MAX.try_into().unwrap());
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MAX).as_fixnum(), RUBY_FIXNUM_MAX.try_into().unwrap());
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MIN).as_fixnum(), RUBY_FIXNUM_MIN.try_into().unwrap());
    }

    #[test]
    #[should_panic]
    fn value_from_fixnum_too_big_usize() {
        assert_eq!(VALUE::fixnum_from_usize((RUBY_FIXNUM_MAX+1) as usize), VALUE(1));
    }

    #[test]
    #[should_panic]
    fn value_from_fixnum_too_big_isize() {
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MAX+1), VALUE(1));
    }

    #[test]
    #[should_panic]
    fn value_from_fixnum_too_small_usize() {
        assert_eq!(VALUE::fixnum_from_usize((RUBY_FIXNUM_MIN-1) as usize), VALUE(1));
    }

    #[test]
    #[should_panic]
    fn value_from_fixnum_too_small_isize() {
        assert_eq!(VALUE::fixnum_from_isize(RUBY_FIXNUM_MIN-1), VALUE(1));
    }

    #[test]
    fn value_fmt_debug() {
        assert_eq!("VALUE(0xcafe)", format!("{:?}", VALUE(0xcafe)));
        let alternate = format!("{:#?}", eval("::Hash"));
        assert!(alternate.contains("Hash"), "'Hash' not substring of '{alternate}'");
    }
}
#[cfg(test)]
pub use test_utils::*;

/// Get class name from a class pointer. For anonymous classes, includes the
/// superclass name for context (e.g. `#<Class(String):0x00007f...>`). For
/// singleton classes, includes the attached object (e.g. `#<Class:Foo>`)
/// instead of collapsing to `Class` like `rb_class2name` does.
pub fn get_class_name(class: VALUE) -> String {
    // For singleton classes, rb_class2name resolves through rb_class_real and
    // would just say "Class". Mirror Ruby's inspect instead: #<Class:Foo> for the
    // singleton class of a class/module, #<Class:#<Foo>> for that of an instance.
    if class.is_singleton_class() {
        let attached = unsafe { rb_class_attached_object(class) };
        let attached_name = if unsafe { RB_TYPE_P(attached, RUBY_T_CLASS) || RB_TYPE_P(attached, RUBY_T_MODULE) } {
            get_class_name(attached)
        } else {
            // rb_obj_class skips singleton classes; class_of() would return `class` and recurse forever.
            format!("#<{}>", get_class_name(unsafe { rb_obj_class(attached) }))
        };
        return format!("#<Class:{attached_name}>");
    }

    // type checks for rb_class2name()
    let name = if unsafe { RB_TYPE_P(class, RUBY_T_MODULE) || RB_TYPE_P(class, RUBY_T_CLASS) } {
        Some(class)
    } else {
        None
    }.and_then(|class| unsafe {
        cstr_to_rust_string(rb_class2name(class))
    }).unwrap_or_else(|| "Unknown".to_string());

    // For anonymous classes, include the superclass name for context.
    // Use rb_class_real to resolve through iclasses (internal include/prepend
    // wrappers) before checking rb_mod_name, which returns Qnil for anonymous classes.
    // e.g. "#<Class:0x7f...>" with superclass String => "#<Class(String):0x7f...>"
    if unsafe { RB_TYPE_P(class, RUBY_T_CLASS) && rb_mod_name(rb_class_real(class)) == Qnil } {
        let super_class = unsafe { rb_class_get_superclass(class) };
        if super_class != Qnil {
            let super_name = get_class_name(super_class);
            return format!("#<Class({super_name}):{:#x}>", class.0);
        }
    }

    name
}

// Return the module name for a given module or class. For anonymous modules, returns None since
// rb_mod_name returns Qnil.
pub fn get_module_name(module: VALUE) -> Option<String> {
    // type checks for rb_mod_name()
    assert!(unsafe { RB_TYPE_P(module, RUBY_T_MODULE) || RB_TYPE_P(module, RUBY_T_CLASS) }, "Expected class or module");
    let name = unsafe { rb_mod_name(module) };
    if name == Qnil {
        None
    } else {
        Some(ruby_str_to_rust_string(name))
    }
}


#[cfg(test)]
mod class_name_tests {
    use super::*;
    use test_utils::{eval, with_rubyvm};

    #[test]
    fn named_class() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("String")), "String");
        });
    }

    #[test]
    fn named_module() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("Kernel")), "Kernel");
        });
    }

    #[test]
    fn anonymous_class_includes_superclass() {
        with_rubyvm(|| {
            let name = get_class_name(eval("Class.new(String)"));
            assert!(name.starts_with("#<Class(String):0x"), "got: {name}");
        });
    }

    #[test]
    fn anonymous_class_nested_superclass() {
        with_rubyvm(|| {
            let name = get_class_name(eval("Class.new(Class.new(String))"));
            assert!(name.starts_with("#<Class(#<Class(String):0x"), "got: {name}");
        });
    }

    #[test]
    fn anonymous_module_unchanged() {
        with_rubyvm(|| {
            let name = get_class_name(eval("Module.new"));
            assert!(name.starts_with("#<Module:0x"), "got: {name}");
        });
    }

    #[test]
    fn singleton_class_of_class() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("String.singleton_class")), "#<Class:String>");
        });
    }

    #[test]
    fn singleton_class_of_module() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("Kernel.singleton_class")), "#<Class:Kernel>");
        });
    }

    #[test]
    fn singleton_class_of_singleton_class() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("String.singleton_class.singleton_class")), "#<Class:#<Class:String>>");
        });
    }

    #[test]
    fn singleton_class_of_instance() {
        with_rubyvm(|| {
            assert_eq!(get_class_name(eval("Object.new.singleton_class")), "#<Class:#<Object>>");
        });
    }

    #[test]
    fn singleton_class_of_anonymous_class() {
        with_rubyvm(|| {
            let name = get_class_name(eval("Class.new(String).singleton_class"));
            assert!(name.starts_with("#<Class:#<Class(String):0x"), "got: {name}");
        });
    }

}

pub fn class_has_leaf_allocator(class: VALUE) -> bool {
    // Reading a singleton class's allocator raises, which makes it non-leaf.
    if unsafe { rb_zjit_singleton_class_p(class) } { return false; }

    // empty_hash_alloc
    if class == unsafe { rb_cHash } { return true; }
    // empty_ary_alloc
    if class == unsafe { rb_cArray } { return true; }
    // empty_str_alloc
    if class == unsafe { rb_cString } { return true; }
    // rb_reg_s_alloc
    if class == unsafe { rb_cRegexp } { return true; }
    // struct_alloc, used by every Struct subclass, is leaf: it reads the members kept in the
    // inline field of the class and allocates, without calling into Ruby or writing anything.
    if unsafe { rb_zjit_class_has_struct_allocator(class) } { return true; }
    // rb_class_allocate_instance
    unsafe { rb_zjit_class_has_default_allocator(class) }
}

/// Whether a method ISEQ defined on `owner` is guaranteed to run with a `self`
/// that is a heap (non-immediate) object.
///
/// True only for plain `def` methods (`ISEQ_TYPE_METHOD`) defined on a normal,
/// initialized, non-singleton class that uses the default allocator
/// (`rb_class_allocate_instance`). The receiver of such a method is always
/// `kind_of?` the owner, and no user class with the default allocator can be
/// inserted into the ancestry of an immediate, so `self` cannot be an immediate.
///
/// The default-allocator check alone is not sufficient: `Object`, `BasicObject`,
/// and `Numeric` use the default allocator yet are ancestors of immediates (e.g.
/// `Integer`). Every such class is also an ancestor of `Integer`, so a single
/// `rb_obj_is_kind_of(<a fixnum>, owner)` check rules all of them out.
///
/// Returns `false` conservatively for anything that doesn't clearly qualify
/// (modules, singleton classes, custom allocators, non-`def` ISEQs, etc.).
pub fn iseq_self_is_heap_object(iseq: IseqPtr, owner: VALUE) -> bool {
    if unsafe { rb_get_iseq_body_type(iseq) } != ISEQ_TYPE_METHOD { return false; }
    if !unsafe { RB_TYPE_P(owner, RUBY_T_CLASS) } { return false; }
    // Check non-singleton before reading the allocator (reading it otherwise
    // aborts).
    // TODO(max): Determine if we can loosen this to allow methods defined on singleton classes.
    if unsafe { rb_zjit_singleton_class_p(owner) } { return false; }
    if !unsafe { rb_zjit_class_has_default_allocator(owner) } { return false; }
    // Exclude Object/BasicObject/Numeric and friends: classes that use the default
    // allocator but sit above an immediate class in the ancestry chain. They are
    // all ancestors of Integer, so this single check covers every immediate type.
    if unsafe { rb_obj_is_kind_of(VALUE::fixnum_from_usize(0), owner) }.test() { return false; }
    true
}

/// Interned ID values for Ruby symbols and method names.
/// See [type@crate::cruby::ID] and usages outside of ZJIT.
pub(crate) mod ids {
    use std::sync::atomic::AtomicU64;
    /// Globals to cache IDs on boot. Atomic to use with relaxed ordering
    /// so reads can happen without `unsafe`. Synchronization done through
    /// the VM lock.
    macro_rules! def_ids {
        ($(name: $name:ident $(content: $content:literal)?)*) => {
            $(
                pub static $name: AtomicU64 = AtomicU64::new(0);
            )*

            pub(crate) fn init() {
                $(
                    let content = stringify!($name);
                    _ = content;
                    $(let content = &$content;)?
                    let ptr: *const u8 = content.as_ptr();

                    // Lookup and cache each ID
                    $name.store(
                        unsafe { $crate::cruby::rb_intern2(ptr.cast(), content.len() as _) }.0,
                        std::sync::atomic::Ordering::Relaxed
                    );
                )*

            }
        }
    }

    def_ids! {
        name: NULL               content: b""
        name: respond_to_missing content: b"respond_to_missing?"
        name: respond_to         content: b"respond_to?"
        name: method_missing
        name: eq                 content: b"=="
        name: string_eq          content: b"String#=="
        name: include_p          content: b"include?"
        name: to_ary
        name: to_s
        name: to_str
        name: compile
        name: eval
        name: plus               content: b"+"
        name: minus              content: b"-"
        name: mult               content: b"*"
        name: div                content: b"/"
        name: modulo             content: b"%"
        name: neq                content: b"!="
        name: lt                 content: b"<"
        name: le                 content: b"<="
        name: gt                 content: b">"
        name: ge                 content: b">="
        name: and                content: b"&"
        name: or                 content: b"|"
        name: xor                content: b"^"
        name: freeze
        name: minusat            content: b"-@"
        name: aref               content: b"[]"
        name: rb_ivar_get_at_no_ractor_check
        name: rb_jit_io_buffer_readable_ptr
        name: rb_jit_ruby2_keywords_splat_p
        name: rb_mod_name
        name: RUBY_FL_FREEZE
        name: RUBY_ELTS_SHARED
        name: STR_DEPENDANT_MASK
        name: U8
        name: u16
        name: U16
        name: u32
        name: U32
        name: RubyVM
        name: ZJIT
        name: induce_side_exit_bang       content: b"induce_side_exit!"
        name: induce_compile_failure_bang content: b"induce_compile_failure!"
        name: induce_breakpoint_bang      content: b"induce_breakpoint!"
    }

    /// Get an CRuby `ID` to an interned string, e.g. a particular method name.
    macro_rules! ID {
        ($id_name:ident) => {{
            let id = $crate::cruby::ids::$id_name.load(std::sync::atomic::Ordering::Relaxed);
            debug_assert_ne!(0, id, "ids module should be initialized");
            $crate::cruby::ID(id)
        }}
    }
    pub(crate) use ID;
}
pub(crate) use ids::ID;
