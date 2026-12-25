//! High-level intermediary representation (IR) in static single-assignment (SSA) form.

// We use the YARV bytecode constants which have a CRuby-style name
#![allow(non_upper_case_globals)]

#![allow(clippy::if_same_then_else)]
#![allow(clippy::match_like_matches_macro)]
use crate::{
    cast::IntoUsize, codegen::{max_iseq_versions, update_cref}, cruby::*, invariants::{self, iseq_seen_ep_escape}, json::Json, options::{DumpHIR, InlineDepth, debug, get_option}, payload::get_or_create_iseq_payload, profile::reset_profiles_remaining, state::{self, ZJITState},
    vm_frame::{ArgumentLayout, ControlFrame, EnvField, LocalEPOffset},
};
use std::{
    cell::RefCell, collections::{HashMap, HashSet, VecDeque}, ffi::{c_void, c_uint, c_int, CStr}, fmt::Display, ptr, slice::Iter,
    sync::atomic::Ordering,
};
use crate::hir_type::{Type, types};
use crate::hir_effect::{Effect, abstract_heaps, effects};
use crate::bitset::BitSet;
use crate::profile::{ProfiledType, SplatLength, TypeDistributionSummary};
use crate::stats::{Counter, incr_counter};
use SendFallbackReason::*;
pub use crate::backend::lir::{F64BinOp, F64BoolCmpOp, F64UnaryOp};

pub(crate) mod tests;
mod opt_tests;

#[allow(unused_macros)]
macro_rules! hir_comment {
    ($func:expr, $block:expr, $($arg:tt)*) => {
        // If a diagnostic dump is requested, enrich it with HIR comments. Otherwise, avoid
        // allocating comment strings or adding comment instructions that nobody can observe.
        let enable_comment = $crate::options::get_option_ref!(dump_hir_init).is_some() ||
            $crate::options::get_option_ref!(dump_hir_opt).is_some() ||
            $crate::options::get_option_ref!(dump_hir_graphviz).is_some() ||
            $crate::options::get_option!(dump_hir_iongraph) ||
            $crate::options::get_option_ref!(dump_lir).is_some() ||
            $crate::options::get_option_ref!(dump_disasm).is_some();
        if enable_comment {
            $func.push_comment($block, format!($($arg)*));
        }
    };
}

#[allow(unused_imports)]
pub(crate) use hir_comment;
use crate::options::INLINE_BUDGET_UNLIMITED;

/// An index of an [`Insn`] in a [`Function`]. This is a popular
/// type since this effectively acts as a pointer to an [`Insn`].
/// See also: [`Function::find`].
#[derive(Copy, Clone, Ord, PartialOrd, Eq, PartialEq, Hash, Debug)]
pub struct InsnId(pub u32);

impl From<InsnId> for usize {
    fn from(val: InsnId) -> Self {
        val.0.to_usize()
    }
}

impl From<usize> for InsnId {
    fn from(val: usize) -> Self {
        InsnId(val.try_into().expect("InsnId should fit in u32"))
    }
}

impl<T> std::ops::Index<InsnId> for [T] {
    type Output = T;
    #[inline]
    fn index(&self, i: InsnId) -> &T { &self[usize::from(i)] }
}

impl<T> std::ops::IndexMut<InsnId> for [T] {
    #[inline]
    fn index_mut(&mut self, i: InsnId) -> &mut T { &mut self[usize::from(i)] }
}

impl<T> std::ops::Index<InsnId> for Vec<T> {
    type Output = T;
    #[inline]
    fn index(&self, i: InsnId) -> &T { &self[usize::from(i)] }
}

impl<T> std::ops::IndexMut<InsnId> for Vec<T> {
    #[inline]
    fn index_mut(&mut self, i: InsnId) -> &mut T { &mut self[usize::from(i)] }
}

impl std::fmt::Display for InsnId {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "v{}", self.0)
    }
}

/// The index of a [`Block`], which effectively acts like a pointer.
#[derive(Copy, Clone, Eq, PartialEq, Hash, Debug, PartialOrd, Ord)]
pub struct BlockId(pub u32);

impl From<BlockId> for usize {
    fn from(val: BlockId) -> Self {
        val.0.to_usize()
    }
}

impl From<usize> for BlockId {
    fn from(val: usize) -> Self {
        BlockId(val.try_into().expect("BlockId should fit in u32"))
    }
}

impl<T> std::ops::Index<BlockId> for [T] {
    type Output = T;
    #[inline]
    fn index(&self, i: BlockId) -> &T { &self[usize::from(i)] }
}

impl<T> std::ops::IndexMut<BlockId> for [T] {
    #[inline]
    fn index_mut(&mut self, i: BlockId) -> &mut T { &mut self[usize::from(i)] }
}

impl<T> std::ops::Index<BlockId> for Vec<T> {
    type Output = T;
    #[inline]
    fn index(&self, i: BlockId) -> &T { &self[usize::from(i)] }
}

impl<T> std::ops::IndexMut<BlockId> for Vec<T> {
    #[inline]
    fn index_mut(&mut self, i: BlockId) -> &mut T { &mut self[usize::from(i)] }
}

impl std::fmt::Display for BlockId {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "bb{}", self.0)
    }
}

type InsnSet = BitSet<InsnId>;
type BlockSet = BitSet<BlockId>;
/// A bit for each local in a frame, matched by local table index.
pub type LocalSet = BitSet<usize>;

fn write_vec<T: std::fmt::Display>(f: &mut std::fmt::Formatter, objs: &Vec<T>) -> std::fmt::Result {
    write!(f, "[")?;
    let mut prefix = "";
    for obj in objs {
        write!(f, "{prefix}{obj}")?;
        prefix = ", ";
    }
    write!(f, "]")
}

impl std::fmt::Display for VALUE {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        self.print(&PtrPrintMap::identity()).fmt(f)
    }
}

impl VALUE {
    pub fn print(self, ptr_map: &PtrPrintMap) -> VALUEPrinter<'_> {
        VALUEPrinter { inner: self, ptr_map }
    }
}

/// Print adaptor for [`VALUE`]. See [`PtrPrintMap`].
pub struct VALUEPrinter<'a> {
    inner: VALUE,
    ptr_map: &'a PtrPrintMap,
}

impl<'a> std::fmt::Display for VALUEPrinter<'a> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self.inner {
            val if val.fixnum_p() => write!(f, "{}", val.as_fixnum()),
            Qnil => write!(f, "nil"),
            Qtrue => write!(f, "true"),
            Qfalse => write!(f, "false"),
            val => write!(f, "VALUE({:p})", self.ptr_map.map_ptr(val.as_ptr::<VALUE>())),
        }
    }
}

#[derive(Debug, PartialEq, Clone)]
pub struct BranchEdge {
    pub target: BlockId,
    pub args: Vec<InsnId>,
}

impl std::fmt::Display for BranchEdge {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "{}(", self.target)?;
        let mut prefix = "";
        for arg in &self.args {
            write!(f, "{prefix}{arg}")?;
            prefix = ", ";
        }
        write!(f, ")")
    }
}

/// Invalidation reasons
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Invariant {
    /// Basic operation is redefined
    BOPRedefined {
        /// {klass}_REDEFINED_OP_FLAG
        klass: RedefinitionFlag,
        /// BOP_{bop}
        bop: ruby_basic_operators,
    },
    MethodRedefined {
        /// The class object whose method we want to assume unchanged
        klass: VALUE,
        /// The method ID of the method we want to assume unchanged
        method: ID,
        /// The callable method entry that we want to track
        cme: *const rb_callable_method_entry_t,
    },
    /// A constant path whose segments must have not been written to for the
    /// following code to be valid.
    StableConstantNames {
        const_path: rb_const_path_t,
        /// The lexical scope (`rb_cref_t`) of the path, if known. A constant defined in a class
        /// that this scope doesn't search can't change what the first segment resolves to.
        /// `const_path` is interned, so this also keeps optimize_patch_points() from
        /// merging the same path in different lexical scopes, e.g. `Base` in an inlined method.
        cref: Option<ptr::NonNull<rb_cref_t>>,
    },
    /// TracePoint is not enabled. If TracePoint is enabled, this is invalidated.
    NoTracePoint,
    /// No NEWOBJ internal event hook is active. The inline allocation fast path
    /// bypasses rb_newobj, so it can't fire NEWOBJ; this is invalidated when such
    /// a hook is enabled.
    NoNewObjHook,
    /// cfp->ep is not escaped to the heap on the ISEQ
    NoEPEscape(IseqPtr),
    /// There is one ractor running. If a non-root ractor gets spawned, this is invalidated.
    SingleRactorMode,
    /// Objects of this class have no singleton class.
    /// When a singleton class is created for an object of this class, this is invalidated.
    NoSingletonClass {
        klass: VALUE,
    },
    /// Only the root box is active, so we can safely read from the prime classext.
    /// Invalidated if a non-root box duplicates any classext.
    RootBoxOnly,
}

impl Invariant {
    pub fn print(self, ptr_map: &PtrPrintMap) -> InvariantPrinter<'_> {
        InvariantPrinter { inner: self, ptr_map }
    }
}

impl Display for Invariant {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.print(&PtrPrintMap::identity()).fmt(f)
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum SpecialObjectType {
    VMCore = 1,
    CBase = 2,
    ConstBase = 3,
    Unset = 4,
}

impl From<u32> for SpecialObjectType {
    fn from(value: u32) -> Self {
        match value {
            VM_SPECIAL_OBJECT_VMCORE => SpecialObjectType::VMCore,
            VM_SPECIAL_OBJECT_CBASE => SpecialObjectType::CBase,
            VM_SPECIAL_OBJECT_CONST_BASE => SpecialObjectType::ConstBase,
            VM_SPECIAL_OBJECT_UNSET => SpecialObjectType::Unset,
            _ => panic!("Invalid special object type: {value}"),
        }
    }
}

impl From<SpecialObjectType> for u64 {
    fn from(special_type: SpecialObjectType) -> Self {
        special_type as u64
    }
}

impl std::fmt::Display for SpecialObjectType {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            SpecialObjectType::VMCore => write!(f, "VMCore"),
            SpecialObjectType::CBase => write!(f, "CBase"),
            SpecialObjectType::ConstBase => write!(f, "ConstBase"),
            SpecialObjectType::Unset => write!(f, "Unset"),
        }
    }
}

/// Print adaptor for [`Invariant`]. See [`PtrPrintMap`].
pub struct InvariantPrinter<'a> {
    inner: Invariant,
    ptr_map: &'a PtrPrintMap,
}

impl<'a> std::fmt::Display for InvariantPrinter<'a> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self.inner {
            Invariant::BOPRedefined { klass, bop } => {
                write!(f, "BOPRedefined(")?;
                match klass {
                    INTEGER_REDEFINED_OP_FLAG => write!(f, "INTEGER_REDEFINED_OP_FLAG")?,
                    STRING_REDEFINED_OP_FLAG => write!(f, "STRING_REDEFINED_OP_FLAG")?,
                    ARRAY_REDEFINED_OP_FLAG => write!(f, "ARRAY_REDEFINED_OP_FLAG")?,
                    HASH_REDEFINED_OP_FLAG => write!(f, "HASH_REDEFINED_OP_FLAG")?,
                    _ => write!(f, "{klass}")?,
                }
                write!(f, ", ")?;
                match bop {
                    BOP_PLUS     => write!(f, "BOP_PLUS")?,
                    BOP_MINUS    => write!(f, "BOP_MINUS")?,
                    BOP_MULT     => write!(f, "BOP_MULT")?,
                    BOP_DIV      => write!(f, "BOP_DIV")?,
                    BOP_MOD      => write!(f, "BOP_MOD")?,
                    BOP_EQ       => write!(f, "BOP_EQ")?,
                    BOP_EQQ      => write!(f, "BOP_EQQ")?,
                    BOP_LT       => write!(f, "BOP_LT")?,
                    BOP_LE       => write!(f, "BOP_LE")?,
                    BOP_LTLT     => write!(f, "BOP_LTLT")?,
                    BOP_AREF     => write!(f, "BOP_AREF")?,
                    BOP_ASET     => write!(f, "BOP_ASET")?,
                    BOP_LENGTH   => write!(f, "BOP_LENGTH")?,
                    BOP_SIZE     => write!(f, "BOP_SIZE")?,
                    BOP_EMPTY_P  => write!(f, "BOP_EMPTY_P")?,
                    BOP_NIL_P    => write!(f, "BOP_NIL_P")?,
                    BOP_SUCC     => write!(f, "BOP_SUCC")?,
                    BOP_GT       => write!(f, "BOP_GT")?,
                    BOP_GE       => write!(f, "BOP_GE")?,
                    BOP_NOT      => write!(f, "BOP_NOT")?,
                    BOP_NEQ      => write!(f, "BOP_NEQ")?,
                    BOP_MATCH    => write!(f, "BOP_MATCH")?,
                    BOP_FREEZE   => write!(f, "BOP_FREEZE")?,
                    BOP_UMINUS   => write!(f, "BOP_UMINUS")?,
                    BOP_MAX      => write!(f, "BOP_MAX")?,
                    BOP_MIN      => write!(f, "BOP_MIN")?,
                    BOP_HASH     => write!(f, "BOP_HASH")?,
                    BOP_CALL     => write!(f, "BOP_CALL")?,
                    BOP_AND      => write!(f, "BOP_AND")?,
                    BOP_OR       => write!(f, "BOP_OR")?,
                    BOP_CMP      => write!(f, "BOP_CMP")?,
                    BOP_DEFAULT  => write!(f, "BOP_DEFAULT")?,
                    BOP_PACK     => write!(f, "BOP_PACK")?,
                    BOP_INCLUDE_P => write!(f, "BOP_INCLUDE_P")?,
                    _ => write!(f, "{bop}")?,
                }
                write!(f, ")")
            }
            Invariant::MethodRedefined { klass, method, cme } => {
                let class_name = get_class_name(klass);
                write!(f, "MethodRedefined({class_name}@{:p}, {}@{:p}, cme:{:p})",
                    self.ptr_map.map_ptr(klass.as_ptr::<VALUE>()),
                    method.contents_lossy(),
                    self.ptr_map.map_id(method.0),
                    self.ptr_map.map_ptr(cme)
                )
            }
            Invariant::StableConstantNames { const_path, .. } => {
                let word = ptr::without_provenance::<u64>(const_path);
                write!(f, "StableConstantNames({:p}, ", self.ptr_map.map_ptr(word))?;
                let mut sep = if const_path_absolute_p(const_path) { "::" } else { "" };
                for id in const_path_ids(const_path) {
                    write!(f, "{sep}{}", id.contents_lossy())?;
                    sep = "::";
                }
                write!(f, ")")
            }
            Invariant::NoTracePoint => write!(f, "NoTracePoint"),
            Invariant::NoNewObjHook => write!(f, "NoNewObjHook"),
            Invariant::NoEPEscape(iseq) => write!(f, "NoEPEscape({})", &iseq_name(iseq)),
            Invariant::SingleRactorMode => write!(f, "SingleRactorMode"),
            Invariant::NoSingletonClass { klass } => {
                let class_name = get_class_name(klass);
                write!(f, "NoSingletonClass({}@{:p})",
                    class_name,
                    self.ptr_map.map_ptr(klass.as_ptr::<VALUE>()))
            }
            Invariant::RootBoxOnly => write!(f, "RootBoxOnly"),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Copy)]
pub enum Const {
    Value(VALUE),
    CBool(bool),
    CInt8(i8),
    CInt16(i16),
    CInt32(i32),
    CInt64(i64),
    CUInt8(u8),
    CUInt16(u16),
    CUInt32(u32),
    CAttrIndex(attr_index_t),
    CShape(ShapeId),
    CUInt64(u64),
    CPtr(*const u8),
    CDouble(f64),
}

impl std::fmt::Display for Const {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        self.print(&PtrPrintMap::identity()).fmt(f)
    }
}

impl Const {
    pub fn print<'a>(&'a self, ptr_map: &'a PtrPrintMap) -> ConstPrinter<'a> {
        ConstPrinter { inner: self, ptr_map }
    }
}

#[derive(Clone, Copy)]
pub enum RangeType {
    Inclusive = 0, // include the end value
    Exclusive = 1, // exclude the end value
}

impl std::fmt::Display for RangeType {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "{}", match self {
            RangeType::Inclusive => "NewRangeInclusive",
            RangeType::Exclusive => "NewRangeExclusive",
        })
    }
}

impl std::fmt::Debug for RangeType {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        write!(f, "{self}")
    }
}

impl From<u32> for RangeType {
    fn from(flag: u32) -> Self {
        match flag {
            0 => RangeType::Inclusive,
            1 => RangeType::Exclusive,
            _ => panic!("Invalid range flag: {flag}"),
        }
    }
}

/// Special regex backref symbol types
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum SpecialBackrefSymbol {
    LastMatch,     // $&
    PreMatch,      // $`
    PostMatch,     // $'
    LastGroup,     // $+
}

impl TryFrom<u8> for SpecialBackrefSymbol {
    type Error = String;

    fn try_from(value: u8) -> Result<Self, Self::Error> {
        match value as char {
            '&' => Ok(SpecialBackrefSymbol::LastMatch),
            '`' => Ok(SpecialBackrefSymbol::PreMatch),
            '\'' => Ok(SpecialBackrefSymbol::PostMatch),
            '+' => Ok(SpecialBackrefSymbol::LastGroup),
            c => Err(format!("invalid backref symbol: '{c}'")),
        }
    }
}

/// Print adaptor for [`Const`]. See [`PtrPrintMap`].
pub struct ConstPrinter<'a> {
    inner: &'a Const,
    ptr_map: &'a PtrPrintMap,
}

impl<'a> std::fmt::Display for ConstPrinter<'a> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self.inner {
            Const::Value(val) => write!(f, "Value({})", val.print(self.ptr_map)),
            // Since `&` coerces to a raw pointer, be careful to get `val` and not `&val` here.
            &Const::CPtr(val) => write!(f, "CPtr({:p})", self.ptr_map.map_ptr(val)),
            &Const::CShape(shape_id) => write!(f, "CShape({:p})", self.ptr_map.map_shape(shape_id)),
            &Const::CUInt64(int) => {
                // Print in hex if signed bit is set
                if 0 != int & (1 << (u64::BITS - 1)) {
                    write!(f, "CUInt64(0x{int:x})")
                } else {
                    write!(f, "CUInt64({int})")
                }
            }
            _ => write!(f, "{:?}", self.inner),
        }
    }
}

/// For output stability in tests, we assign each pointer with a stable
/// address the first time we see it. This mapping is off by default;
/// set [`PtrPrintMap::map_ptrs`] to switch it on.
///
/// Because this is extra state external to any pointer being printed, a
/// printing adapter struct that wraps the pointer along with this map is
/// required to make use of this effectively. The [`std::fmt::Display`]
/// implementation on the adapter struct can then be reused to implement
/// `Display` on the inner type with a default [`PtrPrintMap`], which
/// does not perform any mapping.
pub struct PtrPrintMap {
    inner: RefCell<PtrPrintMapInner>,
    map_ptrs: bool,
}

struct PtrPrintMapInner {
    map: HashMap<*const c_void, *const c_void>,
    next_ptr: *const c_void,
}

impl PtrPrintMap {
    /// Return a mapper that maps the pointer to itself.
    pub fn identity() -> Self {
        Self {
            map_ptrs: false,
            inner: RefCell::new(PtrPrintMapInner {
                map: HashMap::default(), next_ptr:
                ptr::without_provenance(0x1000) // Simulate 4 KiB zero page
            })
        }
    }
}

struct Offset(i32);

impl std::fmt::LowerHex for Offset {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        let prefix = if f.alternate() { "0x" } else { "" };
        let bare_hex = format!("{:x}", self.0.abs());
        f.pad_integral(self.0 >= 0, prefix, &bare_hex)
    }
}

/// A trait tailored for [`PtrPrintMap`] to disable coercion of `&*const T` into `*const *const T`.
/// This is implemented for `*const/mut T`, but rules for coercing into `impl Trait` don't consider the
/// underlying type, so we avoid the undesirable coercion. (It would be weird for the treatment of a
/// trait to change based on the set of types that implements it since Rust has a nominal type system.)
pub trait OneLevelPtr: Copy {
    /// Get the address component of the pointer.
    fn addr(self) -> usize;
    /// The layout of the pointed-to type.
    fn pointee_layout(self) -> std::alloc::Layout;
}

impl<T> OneLevelPtr for *const T {
    fn addr(self) -> usize {
        <*const T>::addr(self)
    }

    fn pointee_layout(self) -> std::alloc::Layout {
        std::alloc::Layout::new::<T>()
    }
}

impl<T> OneLevelPtr for *mut T {
    fn addr(self) -> usize {
        <*mut T>::addr(self)
    }

    fn pointee_layout(self) -> std::alloc::Layout {
        std::alloc::Layout::new::<T>()
    }
}

impl PtrPrintMap {
    /// Map a pointer for printing.
    ///
    /// The type bound on this function rejects `&*const T`, which we commonly get through matching:
    ///
    /// ```compile_fail
    /// let value = 0;
    /// let ptr: *const usize = &value;
    /// let ref_to_ptr: &*const usize = &ptr;
    ///
    /// let map = zjit::hir::PtrPrintMap::identity();
    /// // error[E0277]: the trait bound `&*const usize: OneLevelPtr` is not satisfied
    /// map.map_ptr(ref_to_ptr);
    /// ```
    pub fn map_ptr(&self, ptr: impl OneLevelPtr) -> *const c_void {
        let raw = ptr::without_provenance(ptr.addr());
        if !self.map_ptrs {
            return raw
        }

        use std::collections::hash_map::Entry::*;
        let inner = &mut *self.inner.borrow_mut();
        match inner.map.entry(raw) {
            Occupied(entry) => *entry.get(),
            Vacant(entry) => {
                // Pick a fake address that is suitably aligned for the pointee and
                // remember it in the map
                let layout = ptr.pointee_layout();
                let mapped = inner.next_ptr.wrapping_add(inner.next_ptr.align_offset(layout.align()));
                entry.insert(mapped);

                // Bump for the next pointer
                inner.next_ptr = mapped.wrapping_add(layout.size());
                mapped
            }
        }
    }

    /// Map a Ruby ID (index into intern table) for printing
    fn map_id(&self, id: u64) -> *const c_void {
        self.map_ptr(id as *const c_void)
    }

    /// Map an index into a Ruby object (e.g. for an ivar) for printing
    fn map_index(&self, id: u64) -> *const c_void {
        self.map_ptr(id as *const c_void)
    }

    fn map_offset(&self, id: i32) -> Offset {
        Offset(self.map_ptr(id as *const c_void) as i32)
    }

    /// Map shape ID into a pointer for printing
    pub fn map_shape(&self, id: ShapeId) -> *const c_void {
        self.map_ptr(id.0 as *const c_void)
    }
}

#[derive(Debug, Clone, Copy)]
pub enum SideExitReason {
    UnhandledNewarraySend(vm_opt_newarray_send_type),
    UnhandledDuparraySend(u64),
    UnknownSpecialVariable(u64),
    UnhandledHIRThrow,
    UnhandledHIRInvokeBuiltin,
    UnhandledHIRUnknown(InsnId),
    UnhandledYARVInsn(u32),
    UnhandledCallType(CallType),
    UnhandledBlockArg,
    BlockArgNotNil,
    TooManyKeywordParameters,
    FixnumAddOverflow,
    FixnumSubOverflow,
    FixnumMultOverflow,
    FixnumLShiftOverflow,
    GuardType(Type),
    GuardShape(ShapeId),
    ExpandArray,
    GuardNotFrozen,
    GuardNotShared,
    GuardStrIndependent,
    GuardLess,
    GuardGreaterEq,
    GuardIOBufferReadable,
    GuardSuperMethodEntry,
    PatchPoint(Invariant),
    CalleeSideExit,
    Interrupt,
    InvokeBlockHandlerNotIseq,
    InvokeBlockIseqChanged,
    BlockParamWbRequired,
    StackOverflow,
    FixnumModByZero,
    FixnumDivByZero,
    BoxFixnumOverflow,
    CallerSplatLengthMismatch,
    CallerSplatRuby2Keywords,
    DirectiveInduced,
    SendWhileTracing,
    NoProfileSend,
    NoProfileGetIvar,
    NoProfileSetIvar,
    InvokeBlockNotIfunc,
    OnceNotDone,
}

/// Marks a side exit as triggering profiling and recompilation.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct Recompile;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum MethodType {
    Iseq,
    Cfunc,
    Attrset,
    Ivar,
    Bmethod,
    Zsuper,
    Alias,
    Undefined,
    NotImplemented,
    Optimized,
    Missing,
    Refined,
    Null,
}

impl From<u32> for MethodType {
    fn from(value: u32) -> Self {
        match value {
            VM_METHOD_TYPE_ISEQ => MethodType::Iseq,
            VM_METHOD_TYPE_CFUNC => MethodType::Cfunc,
            VM_METHOD_TYPE_ATTRSET => MethodType::Attrset,
            VM_METHOD_TYPE_IVAR => MethodType::Ivar,
            VM_METHOD_TYPE_BMETHOD => MethodType::Bmethod,
            VM_METHOD_TYPE_ZSUPER => MethodType::Zsuper,
            VM_METHOD_TYPE_ALIAS => MethodType::Alias,
            VM_METHOD_TYPE_UNDEF => MethodType::Undefined,
            VM_METHOD_TYPE_NOTIMPLEMENTED => MethodType::NotImplemented,
            VM_METHOD_TYPE_OPTIMIZED => MethodType::Optimized,
            VM_METHOD_TYPE_MISSING => MethodType::Missing,
            VM_METHOD_TYPE_REFINED => MethodType::Refined,
            _ => unreachable!("unknown send_without_block def_type: {}", value),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum OptimizedMethodType {
    Send,
    Call,
    BlockCall,
    StructAref,
    StructAset,
}

impl From<u32> for OptimizedMethodType {
    fn from(value: u32) -> Self {
        match value {
            OPTIMIZED_METHOD_TYPE_SEND => OptimizedMethodType::Send,
            OPTIMIZED_METHOD_TYPE_CALL => OptimizedMethodType::Call,
            OPTIMIZED_METHOD_TYPE_BLOCK_CALL => OptimizedMethodType::BlockCall,
            OPTIMIZED_METHOD_TYPE_STRUCT_AREF => OptimizedMethodType::StructAref,
            OPTIMIZED_METHOD_TYPE_STRUCT_ASET => OptimizedMethodType::StructAset,
            _ => unreachable!("unknown send_without_block optimized method type: {}", value),
        }
    }
}

impl std::fmt::Display for SideExitReason {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            SideExitReason::UnhandledYARVInsn(opcode) => write!(f, "UnhandledYARVInsn({})", insn_name(*opcode as usize)),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_MAX) => write!(f, "UnhandledNewarraySend(MAX)"),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_MIN) => write!(f, "UnhandledNewarraySend(MIN)"),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_HASH) => write!(f, "UnhandledNewarraySend(HASH)"),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_PACK) => write!(f, "UnhandledNewarraySend(PACK)"),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_PACK_BUFFER) => write!(f, "UnhandledNewarraySend(PACK_BUFFER)"),
            SideExitReason::UnhandledNewarraySend(VM_OPT_NEWARRAY_SEND_INCLUDE_P) => write!(f, "UnhandledNewarraySend(INCLUDE_P)"),
            SideExitReason::UnhandledDuparraySend(method_id) => write!(f, "UnhandledDuparraySend({method_id})"),
            SideExitReason::GuardType(guard_type) => write!(f, "GuardType({guard_type})"),
            SideExitReason::GuardNotShared => write!(f, "GuardNotShared"),
            SideExitReason::PatchPoint(invariant) => write!(f, "PatchPoint({invariant})"),
            _ => write!(f, "{self:?}"),
        }
    }
}

/// Result of resolving the receiver type for method dispatch optimization.
/// Represents whether we know the receiver's class statically at compile-time,
/// have profiled type information, or know nothing about it.
pub enum ReceiverTypeResolution {
    /// No profile information available for the receiver
    NoProfile,
    /// The receiver has a monomorphic profile (single type observed, guard needed)
    Monomorphic { profiled_type: ProfiledType },
    /// The receiver is polymorphic (multiple types, none dominant)
    Polymorphic,
    /// The receiver has a skewed polymorphic profile (dominant type with some other types, guard needed)
    SkewedPolymorphic { profiled_type: ProfiledType },
    /// More than N types seen with no clear winner
    Megamorphic,
    /// Megamorphic, but with a significant skew towards one type
    SkewedMegamorphic { profiled_type: ProfiledType },
    /// The receiver's class is statically known at JIT compile-time (no guard needed)
    StaticallyKnown { class: VALUE },
}

struct SendSpecialization {
    /// The original Send instruction.
    insn_id: InsnId,
    recv: InsnId,
    cd: *const rb_call_data,
    ci: *const rb_callinfo,
    flags: u32,
    mid: ID,
    args: Vec<InsnId>,
    send_block: Option<BlockHandler>,
    caller_splat_length: Option<SplatLength>,
    state: InsnId,
    /// The receiver class the Send is specialized for.
    klass: VALUE,
    /// The profiled receiver type to guard on, or None if `klass` is known statically.
    profiled_type: Option<ProfiledType>,
    /// The entry found by lookup, before following aliases (for PatchPoints).
    lookup_cme: *const rb_callable_method_entry_t,
    /// The entry to call, after following aliases.
    cme: *const rb_callable_method_entry_t,
}

/// Reason why a send-ish instruction cannot be optimized from a fallback instruction
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum SendFallbackReason {
    SendCfuncNotVariadic,
    SendNotOptimizedMethodTypeOptimized(OptimizedMethodType),
    SendOperandsNotFixnum,
    SendPolymorphicFallback,
    SendDirectKeywordMismatch,
    SendDirectKeywordCountMismatch,
    SendDirectMissingKeyword,
    SendDirectTooManyKeywords,
    SendPolymorphic,
    SendMegamorphic,
    SendNoProfiles,
    SendCfuncVariadic,
    SendCfuncArrayVariadic,
    SendNotOptimizedMethodType(MethodType),
    SendNotOptimizedNeedPermission,
    /// The block argument is not nil, so we can't optimize to SendWithoutBlockDirect
    SendBlockArgNotNil,
    ObjToStringNotString,
    /// An operand doesn't fit in the integer type that encodes it,
    /// e.g. an argument count that overflows IseqCall's u16.
    OperandTooLarge,
    /// The Proc object for a BMETHOD is not defined by an ISEQ. (See `enum rb_block_type`.)
    BmethodNonIseqProc,
    /// Caller supplies too few or too many arguments than what the callee's parameters expects.
    ArgcParamMismatch,
    /// The call has at least one feature on the caller or callee side that the optimizer does not
    /// support.
    ComplexArgPass,
    /// Caller has keyword arguments but callee doesn't expect them; need to convert to hash.
    UnexpectedKeywordArgs,
    /// A singleton class has been seen for the receiver class, so we skip the optimization
    /// to avoid an invalidation loop.
    SingletonClassSeen,
    /// The super call is passed a block that the optimizer does not support.
    SuperCallWithBlock,
    /// When the `super` is in a block, finding the running CME for guarding requires a loop. Not
    /// supported for now.
    SuperFromBlock,
    /// The profiled super class cannot be found.
    SuperClassNotFound,
    /// The `super` call is in a refined method, whose superclass depends on the caller's refinements.
    SuperFromRefinement,
    /// The `super` call uses a complex argument pattern that the optimizer does not support.
    SuperComplexArgsPass,
    /// The cached target of a `super` call could not be found.
    SuperTargetNotFound,
    /// Attempted to specialize a `super` call that doesn't have profile data.
    SuperNoProfiles,
    /// Cannot optimize the `super` call due to the target method.
    SuperNotOptimizedMethodType(MethodType),
    /// The `super` call is polymorpic.
    SuperPolymorphic,
    /// The `invokeblock` instruction is not yet optimized in `type_specialize`.
    InvokeBlockNotSpecialized,
    /// The runtime block handler at a polymorphic `invokeblock` site did not match any
    /// profiled ISEQ candidate, so the site dispatched through the generic fallback.
    InvokeBlockPolymorphicMiss,
    /// The `sendforward` instruction (argument forwarding `...`) is not yet optimized in
    /// `type_specialize`.
    SendForwardNotSpecialized,
    /// The `invokesuperforward` instruction (super with forwarding `...`) is not yet optimized in
    /// `type_specialize`.
    InvokeSuperForwardNotSpecialized,
    /// The single-ractor-mode assumption could not be made.
    SingleRactorModeRequired,
    /// Initial fallback reason for every instruction, which should be mutated to
    /// a more actionable reason when an attempt to specialize the instruction fails.
    Uncategorized(VmInsnType),
}

impl Display for SendFallbackReason {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            SendCfuncNotVariadic => write!(f, "Send: C function is not variadic"),
            SendNotOptimizedMethodTypeOptimized(opt_type) => write!(f, "Send: unsupported optimized method type {:?}", opt_type),
            SendNotOptimizedNeedPermission => write!(f, "Send: method private or protected and no FCALL"),
            SendOperandsNotFixnum => write!(f, "Send: operands are not fixnums"),
            SendPolymorphicFallback => write!(f, "Send: polymorphic fallback"),
            SendDirectKeywordMismatch => write!(f, "SendDirect: keyword mismatch"),
            SendDirectKeywordCountMismatch => write!(f, "SendDirect: keyword count mismatch"),
            SendDirectMissingKeyword => write!(f, "SendDirect: missing keyword"),
            SendDirectTooManyKeywords => write!(f, "SendDirect: too many keywords for fixnum bitmask"),
            SendPolymorphic => write!(f, "Send: polymorphic call site"),
            SendMegamorphic => write!(f, "Send: megamorphic call site"),
            SendNoProfiles => write!(f, "Send: no profile data available"),
            SendCfuncVariadic => write!(f, "Send: C function is variadic"),
            SendCfuncArrayVariadic => write!(f, "Send: C function expects array variadic"),
            SendNotOptimizedMethodType(method_type) => write!(f, "Send: unsupported method type {:?}", method_type),
            SendBlockArgNotNil => write!(f, "Send: block argument is not nil"),
            ObjToStringNotString => write!(f, "ObjToString: result is not a string"),
            OperandTooLarge => write!(f, "Operand doesn't fit in its encoding"),
            BmethodNonIseqProc => write!(f, "Bmethod: Proc object is not defined by an ISEQ"),
            ArgcParamMismatch => write!(f, "Argument count does not match parameter count"),
            ComplexArgPass => write!(f, "Complex argument passing"),
            UnexpectedKeywordArgs => write!(f, "Unexpected Keyword Args"),
            SingletonClassSeen => write!(f, "Singleton class previously created for receiver class"),
            SuperFromBlock => write!(f, "super: call from within a block"),
            SuperCallWithBlock => write!(f, "super: call made with a block"),
            SuperClassNotFound => write!(f, "super: profiled class cannot be found"),
            SuperFromRefinement => write!(f, "super: call from a refined method"),
            SuperComplexArgsPass => write!(f, "super: complex argument passing to `super` call"),
            SuperNoProfiles => write!(f, "super: no profile data available"),
            SuperNotOptimizedMethodType(method_type) => write!(f, "super: unsupported target method type {:?}", method_type),
            SuperPolymorphic => write!(f, "super: polymorphic call site"),
            SuperTargetNotFound => write!(f, "super: profiled target method cannot be found"),
            InvokeBlockNotSpecialized => write!(f, "InvokeBlock: not yet specialized"),
            InvokeBlockPolymorphicMiss => write!(f, "InvokeBlock: polymorphic dispatch miss"),
            SendForwardNotSpecialized => write!(f, "SendForward: not yet specialized"),
            InvokeSuperForwardNotSpecialized => write!(f, "InvokeSuperForward: not yet specialized"),
            SingleRactorModeRequired => write!(f, "Single-ractor mode required"),
            Uncategorized(insn) => write!(f, "Uncategorized({})", insn_name(insn.to_usize())),
        }
    }
}

/// How a block is passed to a send-like instruction.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum BlockHandler {
    /// Literal block ISEQ (e.g. `foo { ... }`)
    BlockIseq(IseqPtr),
    /// Block arg passed via &proc (e.g. `foo(&block)`)
    BlockArg,
    /// Block arg proven to be a Proc by a guard. The InsnId refers to the
    /// guarded Proc value, which becomes the callee frame's block handler
    /// (a Proc VALUE is itself a valid block handler).
    BlockArgProc(InsnId),
    /// Raw (CInt64) block handler specval, passed straight into the callee frame's
    /// `VM_ENV_DATA_INDEX_SPECVAL` slot (e.g. forwarding `foo(&block)` for the block param proxy).
    SpecVal(InsnId),
}

/// Identifier used by LoadField/StoreField/LoadArg for HIR dumps. Variants
/// without an associated value name internal VM fields that we used to intern
/// as CRuby IDs just to print them; the `Id` variant carries a real CRuby ID
/// (e.g. local variable, ivar, struct field name).
#[allow(non_camel_case_types)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum FieldName {
    Env(EnvField),
    RBASIC_FLAGS,
    code_iseq,
    captured_self,
    shape_id,
    as_heap,
    fields_obj,
    thread_ptr,
    len,
    SelfParam,
    Id(ID),
}

impl std::fmt::Display for FieldName {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        use FieldName::*;
        match self {
            Env(EnvField::MeCref) => f.write_str("VM_ENV_DATA_INDEX_ME_CREF"),
            Env(EnvField::Specval) => f.write_str("VM_ENV_DATA_INDEX_SPECVAL"),
            Env(EnvField::Flags) => f.write_str("VM_ENV_DATA_INDEX_FLAGS"),
            Id(id) if id_is_empty(*id) => f.write_str("<empty>"),
            Id(id) => f.write_str(&id.contents_lossy()),
            SelfParam => f.write_str("self"),
            _ => write!(f, "{self:?}"),
        }
    }
}

impl From<ID> for FieldName {
    fn from(id: ID) -> Self {
        FieldName::Id(id)
    }
}

/// Payload of [`Insn::CCallWithFrame`]. Boxed in the enum to keep `Insn` small.
#[derive(Debug, Clone)]
pub struct CCallWithFrameData {
    pub cd: *const rb_call_data, // cd for falling back to Send
    pub cfunc: *const u8,
    pub recv: InsnId,
    pub args: Vec<InsnId>,
    pub cme: *const rb_callable_method_entry_t,
    pub name: ID,
    pub state: InsnId,
    pub return_type: Type,
    pub elidable: bool,
    pub block: Option<BlockHandler>,
}

/// Payload of [`Insn::SendDirect`]. Boxed in the enum to keep `Insn` small.
#[derive(Debug, Clone)]
pub struct SendDirectData {
    pub recv: InsnId,
    pub cd: *const rb_call_data,
    pub cme: *const rb_callable_method_entry_t,
    pub iseq: IseqPtr,
    pub args: Vec<InsnId>,
    pub jit_entry_idx: u16,
    pub block: Option<BlockHandler>,
    /// Frame state with the callee's normalized arguments; don't exit with it
    pub state: InsnId,
    /// Snapshot of the original send, for exits that re-execute it in the interpreter
    pub exit_state: InsnId,
}

/// A call being inlined: a `send` with its receiver, or an `invokeblock` with its captured block
#[derive(Clone, Copy)]
enum InlineCall {
    /// A [`Insn::SendDirect`]
    Send {
        /// The receiver, below the arguments on the stack
        recv: InsnId,
    },
    /// An [`Insn::InvokeBlockIseqDirect`]. `invokeblock` has no receiver on the stack, and the block's self is `captured->self`.
    InvokeBlock {
        /// The `struct rb_captured_block *`, which is a pointer to the middle of a previous `rb_control_frame_t`.
        captured: InsnId,
    },
}

/// Operands of an [`Insn::PopInlineFrame`]
#[derive(Clone, Copy)]
struct InlineFramePop {
    /// ISEQ of the frame to pop
    iseq: IseqPtr,
    /// Number of arguments that the caller passed to the frame
    argc: usize,
    /// FrameState of the caller at the call that pushed the frame. The caller's SP is restored
    /// from its stack size and `argc`.
    state: InsnId,
}

impl InlineFramePop {
    fn insn(self) -> Insn {
        Insn::PopInlineFrame { iseq: self.iseq, argc: self.argc, state: self.state }
    }
}

/// A method frame inlined with a literal block that may throw. If the block is inlined in the
/// same `inline_methods` pass, a `break` or non-local `return` from the block can pop the frame
/// without a `throw`.
#[derive(Clone, Copy)]
struct InlinedYielder {
    /// The literal block passed to the method
    blockiseq: IseqPtr,
    /// Block the method's `leave` jumps to. It takes the return value as its parameter,
    /// pops the method frame, and continues in the caller after the call.
    return_block: BlockId,
    /// Operands for a PopInlineFrame that pops the method frame
    pop: InlineFramePop,
}

/// How a `break` or non-local `return` from an inlined block can skip unwinding frames with
/// a `throw`
#[derive(Clone, Copy)]
struct InlinedBlockThrowTargets {
    /// Pops the inlined block frame
    block_pop: InlineFramePop,
    /// Pops the method frame that yielded to the block
    yielder_pop: InlineFramePop,
    /// For `break`: the return block of the method frame that yielded to the block. It takes
    /// the break value as the return value of the method and pops the method frame.
    break_target: Option<BlockId>,
    /// For a non-local `return`: the target after popping the method frame that yielded to the block
    return_target: Option<InlinedReturnTarget>,
}

/// Where a non-local `return` from an inlined block goes once the frames in between are popped
#[derive(Clone, Copy)]
enum InlinedReturnTarget {
    /// Return from this function, whose ISEQ is the block's local frame
    Return,
    /// Jump to the return block of the block's local frame, which is an inlined method frame
    Jump(BlockId),
}

/// Payload of [`Insn::CondBranchHasType`]. Boxed in the enum to keep `Insn` small.
#[derive(Debug, Clone)]
pub struct CondBranchHasTypeData {
    pub val: InsnId,
    pub expected: Type,
    pub if_true: BranchEdge,
    pub if_false: BranchEdge,
}

/// Payload of [`Insn::CCallVariadic`]. Boxed in the enum to keep `Insn` small.
#[derive(Debug, Clone)]
pub struct CCallVariadicData {
    pub cfunc: *const u8,
    pub recv: InsnId,
    pub args: Vec<InsnId>,
    pub cme: *const rb_callable_method_entry_t,
    pub name: ID,
    pub state: InsnId,
    pub return_type: Type,
    pub elidable: bool,
    pub block: Option<BlockHandler>,
}

/// An instruction in the SSA IR. The output of an instruction is referred to by the index of
/// the instruction ([`InsnId`]). SSA form enables this, and [`UnionFind`] ([`Function::find`])
/// helps with editing.
#[derive(Debug, Clone)]
pub enum Insn {
    /// Comment that can be inserted into HIR for diagnostics.
    Comment { message: String },

    Const { val: Const },
    /// SSA block parameter. Also used for function parameters in the function's entry block.
    Param,
    /// Load a function argument from the calling convention.
    /// Used in JIT entry blocks. idx is the calling convention index, id is for display.
    LoadArg { idx: u32, id: FieldName, val_type: Type },

    /// Synthetic terminator for the entries superblock. Targets all entry blocks
    /// so that CFG analyses see a single root. Not lowered to machine code.
    Entries { targets: Vec<BlockId> },

    StringCopy { val: InsnId, chilled: bool, state: InsnId },
    StringIntern { val: InsnId, state: InsnId },
    StringConcat { strings: Vec<InsnId>, state: InsnId },
    StringCoderange { string: InsnId, cached: InsnId },
    /// Call rb_str_getbyte with known-Fixnum index
    StringGetbyte { string: InsnId, index: InsnId },
    /// Call rb_str_byte_substr with known-Fixnum beg/len
    StringByteslice { string: InsnId, beg: InsnId, len: InsnId, state: InsnId },
    StringSetbyteFixnum { string: InsnId, index: InsnId, value: InsnId },
    StringAppend { recv: InsnId, other: InsnId, state: InsnId },
    StringAppendCodepoint { recv: InsnId, other: InsnId, state: InsnId },
    StringEqual { left: InsnId, right: InsnId },

    /// Read an unsigned integer from a pointer known to be in bounds
    LoadFixnum { ptr: InsnId, num_bytes: usize, byteswap: bool },

    /// Combine count stack values into a regexp
    ToRegexp { opt: usize, values: Vec<InsnId>, state: InsnId },

    /// Put special object (VMCORE, CBASE, etc.) based on value_type
    PutSpecialObject { value_type: SpecialObjectType, state: InsnId },

    /// Call `to_a` on `val` if the method is defined, or make a new array `[val]` otherwise.
    ToArray { val: InsnId, state: InsnId },
    /// Call `to_a` on `val` if the method is defined, or make a new array `[val]` otherwise. If we
    /// called `to_a`, duplicate the returned array.
    ToNewArray { val: InsnId, state: InsnId },
    NewArray { elements: Vec<InsnId>, state: InsnId },
    /// NewHash contains a vec of (key, value) pairs
    NewHash { elements: Vec<InsnId>, state: InsnId },
    NewRange { low: InsnId, high: InsnId, flag: RangeType, state: InsnId },
    /// Allocate a Range whose low and high are a Fixnum or nil, which skips `<=>` in `range_init`
    NewRangeFixnum { low: InsnId, high: InsnId, flag: RangeType, state: InsnId },
    ArrayDup { val: InsnId, state: InsnId },
    ArrayHash { elements: Vec<InsnId>, state: InsnId },
    ArrayMax { elements: Vec<InsnId>, state: InsnId },
    ArrayMin { elements: Vec<InsnId>, state: InsnId },
    ArrayInclude { elements: Vec<InsnId>, target: InsnId, state: InsnId },
    ArrayPackBuffer { elements: Vec<InsnId>, fmt: InsnId, buffer: Option<InsnId>, state: InsnId },
    DupArrayInclude { ary: VALUE, target: InsnId, state: InsnId },
    /// Extend `left` with the elements from `right`. `left` and `right` must both be `Array`.
    ArrayExtend { left: InsnId, right: InsnId, state: InsnId },
    /// Push `val` onto `array`, where `array` is already `Array`.
    ArrayPush { array: InsnId, val: InsnId, state: InsnId },
    /// Return `array[index]`, where `array` is an `Array` or subclass and `index` is an unboxed
    /// integer. Assumes `index` is positive and in-bounds.
    ArrayAref { array: InsnId, index: InsnId },
    /// Return `array[index]`, where `array` is an `Array` or subclass, `index` is an unboxed
    /// integer, and `length` is an unboxed integer. Assumes `index` is either positive or the
    /// result of [`Insn::AdjustBounds`] (e.g. index -1 for an array of length 3 has already been
    /// adjusted to index 2, so any negative `index` is definitely considered out-of-bounds).
    /// `index` but may be out-of-bounds, in which case it returns `nil`.
    ArrayArefChecked { array: InsnId, index: InsnId, length: InsnId  },
    // ArrayStore lowers to a C function call (rb_ary_store) which can do lots
    // more. It can raise, it fires a write barrier, and it can allocate.
    ArrayStore { array: InsnId, index: InsnId, val: InsnId, state: InsnId },
    ArrayPop { array: InsnId, state: InsnId },
    /// Return the length of the array as a C `long` ([`types::CInt64`])
    ArrayLength { array: InsnId },
    /// Adjust potentially-negative index by the given length, returning the adjusted index. If
    /// still negative, return a negative number, which indicates the index is still out-of-bounds.
    AdjustBounds { index: InsnId, length: InsnId },

    HashAref { hash: InsnId, key: InsnId, state: InsnId },
    HashAset { hash: InsnId, key: InsnId, val: InsnId, state: InsnId },
    HashDup { val: InsnId, state: InsnId },

    /// Allocate an instance of the `val` object without calling `#initialize` on it.
    /// This can:
    /// * raise an exception if `val` is not a class
    /// * run arbitrary code if `val` is a class with a custom allocator
    ObjectAlloc { val: InsnId, state: InsnId },
    /// Allocate an instance of the `val` class without calling `#initialize` on it.
    /// This requires that `class` has the default allocator (for example via `IsMethodCfunc`).
    /// This won't raise or run arbitrary code because `class` has the default allocator.
    ObjectAllocClass { class: VALUE, state: InsnId },

    /// Check if the value is truthy and "return" a C boolean. In reality, we will likely fuse this
    /// with IfTrue/IfFalse in the backend to generate jcc.
    Test { val: InsnId },
    /// Return C `true` if `val`'s method on cd resolves to the cfunc.
    IsMethodCfunc { val: InsnId, cd: *const rb_call_data, cfunc: *const u8, state: InsnId },
    /// Return C `true` if left == right
    IsBitEqual { left: InsnId, right: InsnId },
    /// Return C `true` if left != right
    IsBitNotEqual { left: InsnId, right: InsnId },
    /// Convert a C `bool` to a Ruby `Qtrue`/`Qfalse`. Same as `RBOOL` macro.
    BoxBool { val: InsnId },
    /// Negate Ruby truthiness without dispatching #!.
    BoolNegate { val: InsnId },
    /// Convert a C `long` to a Ruby `Fixnum`. Side exit on overflow.
    BoxFixnum { val: InsnId, state: InsnId },
    UnboxFixnum { val: InsnId },
    FixnumAref { recv: InsnId, index: InsnId },
    // TODO(max): In iseq body types that are not ISEQ_TYPE_METHOD, rewrite to Constant false.
    // `lep_level` is the lexical distance from this insn's iseq up to its local_iseq, used only
    // for the DEFINED_YIELD op_type to materialize the local EP inline. Zero for other op_types.
    Defined { op_type: defined_type, obj: VALUE, pushval: VALUE, v: InsnId, lep_level: u32, state: InsnId },
    GetConstant { klass: InsnId, id: ID, allow_nil: InsnId, state: InsnId },
    GetConstantPath { ic: *const iseq_inline_constant_cache, state: InsnId },
    /// Kernel#block_given? but without pushing a frame. Similar to [`Insn::Defined`] with
    /// `DEFINED_YIELD`
    IsBlockGiven { block_handler: InsnId },
    /// Test the bit at index of val, a Fixnum.
    /// Return Qtrue if the bit is set, else Qfalse.
    FixnumBitCheck { val: InsnId, index: u8 },
    /// Return Qtrue if `val` is an instance of `class`, else Qfalse.
    /// Equivalent to `class_search_ancestor(CLASS_OF(val), class)`.
    IsA { val: InsnId, class: InsnId },
    /// `case`/`when`/`rescue` match check for `pattern` against `target`.
    CheckMatch { target: InsnId, pattern: InsnId, flag: u32, state: InsnId },

    /// Get a global variable named `id`
    GetGlobal { id: ID, state: InsnId },
    /// Set a global variable named `id` to `val`
    SetGlobal { id: ID, val: InsnId, state: InsnId },

    //NewObject?
    /// Get an instance variable `id` from `self_val`, using the inline cache `ic` if present
    GetIvar { self_val: InsnId, id: ID, ic: *const iseq_inline_iv_cache_entry, state: InsnId },
    /// Set `self_val`'s instance variable `id` to `val`, using the inline cache `ic` if present
    SetIvar { self_val: InsnId, id: ID, val: InsnId, ic: *const iseq_inline_iv_cache_entry, state: InsnId },
    /// Check whether an instance variable exists on `self_val`
    DefinedIvar { self_val: InsnId, id: ID, pushval: VALUE, state: InsnId },

    /// Load cfp->pc
    LoadPC,
    /// Load EC
    LoadEC,
    /// Load SP
    LoadSP,
    /// Load cfp->self
    LoadSelf,
    LoadField { recv: InsnId, id: FieldName, offset: i32, return_type: Type, num_bits: u8 },
    /// Write `val` at an offset of `recv`.
    /// When writing a Ruby object to a Ruby object, one must use GuardNotFrozen (or equivalent) before and WriteBarrier after.
    StoreField { recv: InsnId, id: FieldName, offset: i32, val: InsnId, num_bits: u8 },
    WriteBarrier { recv: InsnId, val: InsnId },

    /// Check whether VM_FRAME_FLAG_MODIFIED_BLOCK_PARAM is set in the (already loaded) environment flags.
    /// Returns CBool (0/1).
    IsBlockParamModified { flags: InsnId },
    /// Get the block parameter as a Proc.
    GetBlockParam { level: u32, ep_offset: LocalEPOffset, state: InsnId },
    /// Get the block parameter, which is known to be a symbol, as a Proc.
    SymToProc { level: u32, ep_offset: LocalEPOffset, state: InsnId },
    /// Set a local variable in a higher scope or the heap
    SetLocal { level: u32, ep_offset: LocalEPOffset, val: InsnId, state: InsnId },
    GetSpecialSymbol { symbol_type: SpecialBackrefSymbol, state: InsnId },
    GetSpecialNumber { nth: u64, state: InsnId },

    /// Get a class variable `id`
    GetClassVar { id: ID, ic: *const iseq_inline_cvar_cache_entry, state: InsnId },
    /// Set a class variable `id` to `val`
    SetClassVar { id: ID, val: InsnId, ic: *const iseq_inline_cvar_cache_entry, state: InsnId },

    /// Get the EP at the given level from the current CFP.
    GetEP { level: u32 },

    /// Own a FrameState so that instructions can look up their dominating FrameState when
    /// generating deopt side-exits and frame reconstruction metadata. Does not directly generate
    /// any code.
    Snapshot { state: Box<FrameState> },

    /// Unconditional jump
    Jump(BranchEdge),

    /// Conditional branch
    CondBranch { val: InsnId, if_true: BranchEdge, if_false: BranchEdge },

    /// Conditional branch on a type test: branch to if_true if val has type expected and to
    /// if_false otherwise.
    CondBranchHasType(Box<CondBranchHasTypeData>),

    /// Conditional branch on Ruby truthiness: branch to if_true if val is neither nil nor false
    /// and to if_false otherwise.
    CondBranchTest { val: InsnId, if_true: BranchEdge, if_false: BranchEdge },

    /// Call a C function without pushing a frame
    /// `name` and `owner` are for printing purposes only
    CCall { cfunc: *const u8, recv: InsnId, args: Vec<InsnId>, name: ID, owner: VALUE, return_type: Type, elidable: bool },

    /// Call a C function that pushes a frame
    CCallWithFrame(Box<CCallWithFrameData>),

    /// Call a variadic C function with signature: func(int argc, VALUE *argv, VALUE recv)
    /// This handles frame setup, argv creation, and frame teardown all in one
    CCallVariadic(Box<CCallVariadicData>),

    /// Un-optimized fallback implementation (dynamic dispatch) for send-ish instructions
    /// Ignoring keyword arguments etc for now
    Send {
        recv: InsnId,
        cd: *const rb_call_data,
        block: Option<BlockHandler>,
        args: Vec<InsnId>,
        /// Caller-splat length selected by `add_iseq_to_hir`.
        caller_splat_length: Option<SplatLength>,
        state: InsnId,
        reason: SendFallbackReason,
    },
    SendForward {
        recv: InsnId,
        cd: *const rb_call_data,
        blockiseq: IseqPtr,
        args: Vec<InsnId>,
        state: InsnId,
        reason: SendFallbackReason,
    },
    InvokeSuper {
        recv: InsnId,
        cd: *const rb_call_data,
        blockiseq: IseqPtr,
        args: Vec<InsnId>,
        state: InsnId,
        reason: SendFallbackReason,
    },
    InvokeSuperForward {
        recv: InsnId,
        cd: *const rb_call_data,
        blockiseq: IseqPtr,
        args: Vec<InsnId>,
        state: InsnId,
        reason: SendFallbackReason,
    },
    InvokeBlock {
        cd: *const rb_call_data,
        args: Vec<InsnId>,
        state: InsnId,
        reason: SendFallbackReason,
    },
    /// Optimized invokeblock for IFUNC block handlers.
    /// Calls rb_vm_yield_with_cfunc directly instead of going through rb_vm_invokeblock.
    InvokeBlockIfunc {
        cd: *const rb_call_data,
        block_handler: InsnId,
        args: Vec<InsnId>,
        state: InsnId,
    },
    /// Call Proc#call optimized method type.
    InvokeProc {
        recv: InsnId,
        args: Vec<InsnId>,
        state: InsnId,
    },
    /// Fast-path `yield`: the enclosing frame's block is a known ISEQ block, so push its frame
    /// inline and jump straight to its JIT entry. `iseq` is the comptime-known block iseq; the
    /// tag + iseq-identity guards live in preceding HIR instructions, and `captured` is the
    /// guarded, untagged `struct rb_captured_block *` codegen reads self/ep from. Args are the
    /// positional arguments (lead-only, exact arity).
    InvokeBlockIseqDirect {
        iseq: IseqPtr,
        /// Guarded `struct rb_captured_block *` (block handler with the ISEQ tag masked off).
        captured: InsnId,
        args: Vec<InsnId>,
        state: InsnId,
    },

    /// Optimized ISEQ call
    SendDirect(Box<SendDirectData>),

    /// Push a lighter weight frame used for inlined methods and blocks.
    PushInlineFrame {
        iseq: IseqPtr,
        cme: *const rb_callable_method_entry_t,
        recv: InsnId,
        num_args: u16,
        block: Option<BlockHandler>,
        /// Frame state with the callee's normalized arguments; don't exit with it
        state: InsnId,
        /// Snapshot of the original send, for exits that re-execute it in the interpreter
        exit_state: InsnId,
        /// For an inlined block, the `ep` of `struct rb_captured_block *` becomes the
        /// new frame's parent EP. Then, `cme` is null and `recv` is `captured->self`.
        captured: Option<InsnId>,
    },

    /// Pop a lighter weight frame used for inlined methods and blocks.
    PopInlineFrame {
        iseq: IseqPtr,
        argc: usize,
        state: InsnId,
    },

    // Invoke a builtin function
    InvokeBuiltin {
        bf: *const rb_builtin_function,
        recv: InsnId,
        args: Vec<InsnId>,
        state: InsnId,
        leaf: bool,
        return_type: Type,  // BasicObject for unannotated builtins
    },

    /// Set up frame. Remember the address as the JIT entry for the insn_idx in `jit_entry_insns()[jit_entry_idx]`.
    EntryPoint { jit_entry_idx: Option<usize> },
    /// Control flow instructions
    Return { val: InsnId },
    /// Non-local control flow. See the throw YARV instruction
    /// TODO: Consider turning this into Insn::Jump when inlined.
    Throw { throw_state: u32, val: InsnId, state: InsnId },

    /// Fixnum +, -, *, /, %, ==, <, <=, >, >=, &, |, ^, <<
    FixnumAdd  { left: InsnId, right: InsnId, state: InsnId },
    FixnumSub  { left: InsnId, right: InsnId, state: InsnId },
    FixnumMult { left: InsnId, right: InsnId, state: InsnId },
    FixnumDiv  { left: InsnId, right: InsnId, state: InsnId },
    FixnumMod  { left: InsnId, right: InsnId, state: InsnId },
    FixnumEq   { left: InsnId, right: InsnId },
    FixnumLt   { left: InsnId, right: InsnId },
    FixnumLe   { left: InsnId, right: InsnId },
    FixnumGt   { left: InsnId, right: InsnId },
    FixnumGe   { left: InsnId, right: InsnId },
    FixnumAnd  { left: InsnId, right: InsnId },
    FixnumOr   { left: InsnId, right: InsnId },
    FixnumXor  { left: InsnId, right: InsnId },
    /// CInt64 addition without overflow checks.
    /// Callers must ensure the sum fits in CInt64.
    IntAdd     { left: InsnId, right: InsnId },
    IntLt      { left: InsnId, right: InsnId },
    IntAnd     { left: InsnId, right: InsnId },
    IntOr      { left: InsnId, right: InsnId },
    /// Shift a Fixnum left by a compile-time constant amount in [0, 63]. Side-exits on overflow.
    FixnumLShift { left: InsnId, shift_amount: u8, state: InsnId },
    /// Arithmetic shift of a Fixnum right by a compile-time constant amount in [0, 63].
    FixnumRShift { left: InsnId, shift_amount: u8 },

    /// Convert a Flonum VALUE to an unboxed C double.
    UnboxFloat { val: InsnId },
    /// Convert any Ruby Float VALUE (Flonum or heap RFloat) to an unboxed C double.
    UnboxRubyFloat { val: InsnId },
    /// Convert a Ruby Fixnum VALUE to an unboxed C double.
    FixnumToF64 { val: InsnId },
    /// Convert an unboxed C double to a Ruby Float VALUE.
    BoxFloat { val: InsnId, state: InsnId },
    /// Unboxed C double arithmetic (+, -, *, /).
    F64BinOp { op: F64BinOp, left: InsnId, right: InsnId },
    /// Unboxed C double unary ops (sqrt, neg, abs).
    F64UnaryOp { op: F64UnaryOp, val: InsnId },
    /// libm sin/cos/pow on unboxed C doubles via FP ABI.
    F64Sin { val: InsnId },
    F64Cos { val: InsnId },
    F64Pow { left: InsnId, right: InsnId },
    /// Guard that an unboxed C double is not strictly negative (side-exits on val < 0.0; NaN passes).
    F64GuardNonnegative { val: InsnId, state: InsnId },
    /// Unboxed C double comparisons (unordered => false).
    F64BoolCmp { op: F64BoolCmpOp, left: InsnId, right: InsnId },
    /// Exact Float-vs-Fixnum comparison preserving CRuby's >53-bit integer ordering.
    F64FixnumBoolCmp { op: F64BoolCmpOp, left: InsnId, right: InsnId },
    /// Truncate an unboxed C double to a Fixnum; side-exits on NaN, Infinity, or out-of-Fixnum-range.
    F64ToFixnum { val: InsnId, state: InsnId },

    AnyToString { val: InsnId, state: InsnId },
    /// Convert a Fixnum to a String with rb_fix_to_s(), which shares frozen strings for 0..9
    FixnumToString { val: InsnId, state: InsnId },

    /// Refine the known type information of with additional type information.
    /// Computes the intersection of the existing type and the new type.
    RefineType { val: InsnId, new_type: Type },

    /// Side-exit if val doesn't have the expected type.
    GuardType { val: InsnId, guard_type: Type, state: InsnId, recompile: Option<Recompile> },
    /// Side-exit if val is not the expected Const.
    GuardBitEquals { val: InsnId, expected: Const, reason: Box<SideExitReason>, state: InsnId, recompile: Option<Recompile> },
    /// Side-exit if (val & mask) == 0
    GuardAnyBitSet { val: InsnId, mask: Const, mask_name: Option<ID>, reason: Box<SideExitReason>, state: InsnId, recompile: Option<Recompile> },
    /// Side-exit if (val & mask) != 0
    GuardNoBitsSet { val: InsnId, mask: Const, mask_name: Option<ID>, reason: Box<SideExitReason>, state: InsnId },
    /// Side-exit if val is NULL.
    GuardNotNull { val: InsnId, reason: Box<SideExitReason>, state: InsnId },
    /// Side-exit if left is not greater than or equal to right (both operands are C long).
    GuardGreaterEq { left: InsnId, right: InsnId, reason: Box<SideExitReason>, state: InsnId },
    /// Side-exit if left is not less than right (both operands are C long).
    GuardLess { left: InsnId, right: InsnId, reason: Box<SideExitReason>, state: InsnId },

    /// Generate no code (or padding if necessary) and insert a patch point
    /// that can be rewritten to a side exit when the Invariant is broken.
    PatchPoint { invariant: Invariant, state: InsnId },

    /// Side-exit into the interpreter.
    /// If recompile is not None, the side exit will profile and invalidate the ISEQ
    /// so that it gets recompiled with the new profile data.
    SideExit { state: InsnId, reason: Box<SideExitReason>, recompile: Option<Recompile> },

    /// Increment a counter in ZJIT stats
    IncrCounter(Counter),

    /// Increment a counter in ZJIT stats for the given counter pointer
    IncrCounterPtr { counter_ptr: *mut u64 },

    /// Equivalent of RUBY_VM_CHECK_INTS. Automatically inserted by the compiler before jumps and
    /// return instructions.
    CheckInterrupts { state: InsnId },

    BreakPoint,

    /// Only use this instruction in tests where you need to end a block with
    /// a terminator, but don't ever expect the code to be executed.  This
    /// instruction should never be generated from iseq_to_hir
    Unreachable,
}

/// Macro that enumerates all operands of an Insn, dispatching to caller-provided
/// `$visit_one` macro for a single InsnId field and `$visit_many` macro for a
/// slice/Vec of InsnIds. Used by both `for_each_operand` and `for_each_operand_mut`.
macro_rules! for_each_operand_impl {
    ($self:expr, $visit_one:ident, $visit_many:ident $(, $mut:tt)?) => {
        match $self {
            Insn::Comment { .. }
            | Insn::Const { .. }
            | Insn::Param
            | Insn::LoadArg { .. }
            | Insn::Entries { .. }
            | Insn::EntryPoint { .. }
            | Insn::LoadPC
            | Insn::LoadSP
            | Insn::LoadEC
            | Insn::GetEP { .. }
            | Insn::LoadSelf
            | Insn::BreakPoint | Insn::Unreachable
            | Insn::IncrCounter(_)
            | Insn::IncrCounterPtr { .. } => {}

            Insn::IsBlockGiven { block_handler } => {
                $visit_one!(*block_handler);
            }
            Insn::IsBlockParamModified { flags } => {
                $visit_one!(*flags);
            }
            Insn::CheckMatch { target, pattern, state, .. } => {
                $visit_one!(*target);
                $visit_one!(*pattern);
                $visit_one!(*state);
            }
            Insn::PatchPoint { state, .. }
            | Insn::CheckInterrupts { state }
            | Insn::PutSpecialObject { state, .. }
            | Insn::GetBlockParam { state, .. }
            | Insn::SymToProc { state, .. }
            | Insn::GetConstantPath { state, .. } => {
                $visit_one!(*state);
            }
            Insn::FixnumBitCheck { val, .. } => {
                $visit_one!(*val);
            }
            Insn::ArrayMax { elements, state, .. }
            | Insn::ArrayMin { elements, state, .. }
            | Insn::ArrayHash { elements, state, .. }
            | Insn::NewHash { elements, state, .. }
            | Insn::NewArray { elements, state, .. } => {
                $visit_many!(elements);
                $visit_one!(*state);
            }
            Insn::ArrayInclude { elements, target, state, .. } => {
                $visit_many!(elements);
                $visit_one!(*target);
                $visit_one!(*state);
            }
            Insn::ArrayPackBuffer { elements, fmt, buffer, state, .. } => {
                $visit_many!(elements);
                $visit_one!(*fmt);
                if let Some(buffer) = buffer {
                    $visit_one!(*buffer);
                }
                $visit_one!(*state);
            }
            Insn::DupArrayInclude { target, state, .. } => {
                $visit_one!(*target);
                $visit_one!(*state);
            }
            Insn::NewRange { low, high, state, .. }
            | Insn::NewRangeFixnum { low, high, state, .. } => {
                $visit_one!(*low);
                $visit_one!(*high);
                $visit_one!(*state);
            }
            Insn::StringConcat { strings, state, .. } => {
                $visit_many!(strings);
                $visit_one!(*state);
            }
            Insn::StringCoderange { string, cached } => {
                $visit_one!(*string);
                $visit_one!(*cached);
            }
            Insn::StringGetbyte { string, index } => {
                $visit_one!(*string);
                $visit_one!(*index);
            }
            Insn::StringByteslice { string, beg, len, state } => {
                $visit_one!(*string);
                $visit_one!(*beg);
                $visit_one!(*len);
                $visit_one!(*state);
            }
            Insn::StringSetbyteFixnum { string, index, value } => {
                $visit_one!(*string);
                $visit_one!(*index);
                $visit_one!(*value);
            }
            Insn::StringAppend { recv, other, state }
            | Insn::StringAppendCodepoint { recv, other, state } => {
                $visit_one!(*recv);
                $visit_one!(*other);
                $visit_one!(*state);
            }
            Insn::StringEqual { left, right } => {
                $visit_one!(*left);
                $visit_one!(*right);
            }
            Insn::LoadFixnum { ptr, .. } => {
                $visit_one!(*ptr);
            }
            Insn::ToRegexp { values, state, .. } => {
                $visit_many!(values);
                $visit_one!(*state);
            }
            Insn::RefineType { val, .. }
            | Insn::Return { val }
            | Insn::Test { val }
            | Insn::BoolNegate { val }
            | Insn::BoxBool { val } => {
                $visit_one!(*val);
            }
            Insn::SetGlobal { val, state, .. }
            | Insn::Defined { v: val, state, .. }
            | Insn::StringIntern { val, state }
            | Insn::StringCopy { val, state, .. }
            | Insn::ObjectAlloc { val, state }
            | Insn::GuardType { val, state, .. }
            | Insn::GuardBitEquals { val, state, .. }
            | Insn::GuardAnyBitSet { val, state, .. }
            | Insn::GuardNoBitsSet { val, state, .. }
            | Insn::GuardNotNull { val, state, .. }
            | Insn::ToArray { val, state }
            | Insn::IsMethodCfunc { val, state, .. }
            | Insn::ToNewArray { val, state }
            | Insn::SetLocal { val, state, .. }
            | Insn::BoxFixnum { val, state } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::GuardGreaterEq { left, right, state, .. }
            | Insn::GuardLess { left, right, state, .. } => {
                $visit_one!(*left);
                $visit_one!(*right);
                $visit_one!(*state);
            }
            Insn::Snapshot { state } => {
                $visit_many!(state.stack);
                $visit_many!(state.locals);
                // Option iterates like a 0/1-element slice, so visit_many works here.
                $visit_many!(state.caller);
            }
            Insn::FixnumAdd { left, right, state }
            | Insn::FixnumSub { left, right, state }
            | Insn::FixnumMult { left, right, state }
            | Insn::FixnumDiv { left, right, state }
            | Insn::FixnumMod { left, right, state }
            | Insn::ArrayExtend { left, right, state } => {
                $visit_one!(*left);
                $visit_one!(*right);
                $visit_one!(*state);
            }
            Insn::FixnumLShift { left, shift_amount: _, state } => {
                $visit_one!(*left);
                $visit_one!(*state);
            }
            Insn::FixnumRShift { left, shift_amount: _ } => {
                $visit_one!(*left);
            }
            Insn::UnboxFloat { val }
            | Insn::UnboxRubyFloat { val }
            | Insn::FixnumToF64 { val }
            | Insn::F64UnaryOp { val, .. }
            | Insn::F64Sin { val }
            | Insn::F64Cos { val } => {
                $visit_one!(*val);
            }
            Insn::BoxFloat { val, state }
            | Insn::F64GuardNonnegative { val, state } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::F64BinOp { left, right, .. }
            | Insn::F64Pow { left, right }
            | Insn::F64BoolCmp { left, right, .. }
            | Insn::F64FixnumBoolCmp { left, right, .. } => {
                $visit_one!(*left);
                $visit_one!(*right);
            }
            Insn::F64ToFixnum { val, state } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::FixnumLt { left, right }
            | Insn::FixnumLe { left, right }
            | Insn::FixnumGt { left, right }
            | Insn::FixnumGe { left, right }
            | Insn::FixnumEq { left, right }
            | Insn::FixnumAnd { left, right }
            | Insn::FixnumOr { left, right }
            | Insn::FixnumXor { left, right }
            | Insn::IntAdd { left, right }
            | Insn::IntLt { left, right }
            | Insn::IntAnd { left, right }
            | Insn::IntOr { left, right }
            | Insn::IsBitEqual { left, right }
            | Insn::IsBitNotEqual { left, right } => {
                $visit_one!(*left);
                $visit_one!(*right);
            }
            Insn::Jump(BranchEdge { args, .. }) => {
                $visit_many!(args);
            }
            Insn::CondBranch { val, if_true: BranchEdge { args: true_args, .. }, if_false: BranchEdge { args: false_args, .. } } => {
                $visit_one!(*val);
                $visit_many!(true_args);
                $visit_many!(false_args);
            }
            Insn::CondBranchHasType(insn) => {
                $visit_one!(insn.val);
                $visit_many!(insn.if_true.args);
                $visit_many!(insn.if_false.args);
            }
            Insn::CondBranchTest { val, if_true: BranchEdge { args: true_args, .. }, if_false: BranchEdge { args: false_args, .. } } => {
                $visit_one!(*val);
                $visit_many!(true_args);
                $visit_many!(false_args);
            }
            Insn::ArrayDup { val, state }
            | Insn::Throw { val, state, .. }
            | Insn::HashDup { val, state } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::ArrayAref { array, index } => {
                $visit_one!(*array);
                $visit_one!(*index);
            }
            Insn::ArrayArefChecked { array, index, length } => {
                $visit_one!(*array);
                $visit_one!(*index);
                $visit_one!(*length);
            }
            Insn::ArrayStore { array, index, val, state } => {
                $visit_one!(*array);
                $visit_one!(*index);
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::ArrayPop { array, state } => {
                $visit_one!(*array);
                $visit_one!(*state);
            }
            Insn::ArrayLength { array } => {
                $visit_one!(*array);
            }
            Insn::AdjustBounds { index, length } => {
                $visit_one!(*index);
                $visit_one!(*length);
            }
            Insn::HashAref { hash, key, state } => {
                $visit_one!(*hash);
                $visit_one!(*key);
                $visit_one!(*state);
            }
            Insn::HashAset { hash, key, val, state } => {
                $visit_one!(*hash);
                $visit_one!(*key);
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::Send { recv, args, state, .. }
            | Insn::SendForward { recv, args, state, .. }
            | Insn::InvokeBuiltin { recv, args, state, .. }
            | Insn::InvokeSuper { recv, args, state, .. }
            | Insn::InvokeSuperForward { recv, args, state, .. }
            | Insn::InvokeProc { recv, args, state, .. } => {
                $visit_one!(*recv);
                $visit_many!(args);
                $visit_one!(*state);
            }
            Insn::PushInlineFrame { recv, state, exit_state, block, captured, .. } => {
                $visit_one!(*recv);
                if let Some(BlockHandler::BlockArgProc(id) | BlockHandler::SpecVal(id)) = &$($mut)? *block {
                    $visit_one!(*id);
                }
                $visit_one!(*state);
                $visit_one!(*exit_state);
                if let Some(captured) = &$($mut)? *captured {
                    $visit_one!(*captured);
                }
            }
            // SendDirect/CCallWithFrame/CCallVariadic carry their operands behind a Box,
            // which stable Rust can't destructure in a pattern. visit_one takes a place, so
            // a box field works the same as the deref'd bindings used by other arms.
            Insn::SendDirect(insn) => {
                $visit_one!(insn.recv);
                $visit_many!(insn.args);
                if let Some(BlockHandler::BlockArgProc(id) | BlockHandler::SpecVal(id)) = &$($mut)? insn.block {
                    $visit_one!(*id);
                }
                $visit_one!(insn.state);
                $visit_one!(insn.exit_state);
            }
            Insn::CCallWithFrame(insn) => {
                $visit_one!(insn.recv);
                $visit_many!(insn.args);
                $visit_one!(insn.state);
            }
            Insn::CCallVariadic(insn) => {
                $visit_one!(insn.recv);
                $visit_many!(insn.args);
                $visit_one!(insn.state);
            }
            Insn::InvokeBlock { args, state, .. } => {
                $visit_many!(args);
                $visit_one!(*state);
            }
            Insn::InvokeBlockIseqDirect { captured, args, state, .. } => {
                $visit_one!(*captured);
                $visit_many!(args);
                $visit_one!(*state);
            }
            Insn::InvokeBlockIfunc { block_handler, args, state, .. } => {
                $visit_one!(*block_handler);
                $visit_many!(args);
                $visit_one!(*state);
            }
            Insn::CCall { recv, args, .. } => {
                $visit_one!(*recv);
                $visit_many!(args);
            }
            Insn::GetIvar { self_val, state, .. }
            | Insn::DefinedIvar { self_val, state, .. } => {
                $visit_one!(*self_val);
                $visit_one!(*state);
            }
            Insn::GetConstant { klass, allow_nil, state, .. } => {
                $visit_one!(*klass);
                $visit_one!(*allow_nil);
                $visit_one!(*state);
            }
            Insn::SetIvar { self_val, val, state, .. } => {
                $visit_one!(*self_val);
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::GetClassVar { state, .. }
            | Insn::PopInlineFrame { state, .. } => {
                $visit_one!(*state);
            }
            Insn::SetClassVar { val, state, .. } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::ArrayPush { array, val, state } => {
                $visit_one!(*array);
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::AnyToString { val, state, .. } | Insn::FixnumToString { val, state } => {
                $visit_one!(*val);
                $visit_one!(*state);
            }
            Insn::LoadField { recv, .. } => {
                $visit_one!(*recv);
            }
            Insn::StoreField { recv, val, .. }
            | Insn::WriteBarrier { recv, val } => {
                $visit_one!(*recv);
                $visit_one!(*val);
            }
            Insn::GetGlobal { state, .. }
            | Insn::GetSpecialSymbol { state, .. }
            | Insn::GetSpecialNumber { state, .. }
            | Insn::ObjectAllocClass { state, .. }
            | Insn::SideExit { state, .. } => {
                $visit_one!(*state);
            }
            Insn::UnboxFixnum { val } => {
                $visit_one!(*val);
            }
            Insn::FixnumAref { recv, index } => {
                $visit_one!(*recv);
                $visit_one!(*index);
            }
            Insn::IsA { val, class } => {
                $visit_one!(*val);
                $visit_one!(*class);
            }
        }
    };
}

impl Insn {
    /// Not every instruction returns a value. Return true if the instruction does and false otherwise.
    pub fn has_output(&self) -> bool {
        match self {
            Insn::Comment { .. }
            | Insn::Jump(_)
            | Insn::Entries { .. }
            | Insn::CondBranch { .. } | Insn::CondBranchHasType { .. } | Insn::CondBranchTest { .. }
            | Insn::EntryPoint { .. } | Insn::Return { .. }
            | Insn::PatchPoint { .. } | Insn::SetIvar { .. } | Insn::SetClassVar { .. } | Insn::ArrayExtend { .. }
            | Insn::ArrayPush { .. } | Insn::SideExit { .. } | Insn::SetGlobal { .. }
            | Insn::SetLocal { .. } | Insn::Throw { .. } | Insn::IncrCounter(_) | Insn::IncrCounterPtr { .. }
            | Insn::CheckInterrupts { .. } | Insn::BreakPoint | Insn::Unreachable
            | Insn::StoreField { .. } | Insn::WriteBarrier { .. } | Insn::HashAset { .. }
            | Insn::ArrayStore { .. }
            | Insn::F64GuardNonnegative { .. }
            | Insn::PushInlineFrame { .. } | Insn::PopInlineFrame { .. } => false,
            _ => true,
        }
    }

    /// Return true if the instruction ends a basic block and false otherwise.
    pub fn is_terminator(&self) -> bool {
        match self {
            Insn::Unreachable | Insn::CondBranch { .. } | Insn::CondBranchHasType { .. } | Insn::CondBranchTest { .. }
            | Insn::Jump(_) | Insn::Entries { .. } | Insn::Return { .. } | Insn::SideExit { .. } | Insn::Throw { .. } => true,
            _ => false,
        }
    }

    /// Return true if the instruction is a jump (has successor blocks in the CFG).
    pub fn is_jump(&self) -> bool {
        match self {
            Insn::CondBranch { .. } | Insn::CondBranchHasType { .. } | Insn::CondBranchTest { .. }
            | Insn::Jump(_) | Insn::Entries { .. } => true,
            _ => false,
        }
    }

    /// Return true if the instruction is a dynamic send that can own counters in `send_counters`.
    pub fn is_send(&self) -> bool {
        matches!(self, Insn::Send { .. } | Insn::InvokeSuper { .. })
    }

    /// Call `f` on each operand (InsnId) of this instruction.
    pub fn for_each_operand(&self, mut f: impl FnMut(InsnId)) {
        macro_rules! visit_one { ($p:expr) => { f($p) }; }
        macro_rules! visit_many { ($s:expr) => { for id in ($s).iter() { f(*id) } }; }
        for_each_operand_impl!(self, visit_one, visit_many);
    }

    /// Call `f` on a mutable reference to each operand (InsnId) of this instruction.
    pub fn for_each_operand_mut(&mut self, mut f: impl FnMut(&mut InsnId)) {
        macro_rules! visit_one { ($p:expr) => { f(&mut $p) }; }
        macro_rules! visit_many { ($s:expr) => { for id in ($s).iter_mut() { f(id) } }; }
        for_each_operand_impl!(self, visit_one, visit_many, mut);
    }

    /// Call `f` on each operand, short-circuiting on the first error.
    pub fn try_for_each_operand<E>(&self, mut f: impl FnMut(InsnId) -> Result<(), E>) -> Result<(), E> {
        macro_rules! visit_one { ($p:expr) => { f($p)? }; }
        macro_rules! visit_many { ($s:expr) => { for id in ($s).iter() { f(*id)? } }; }
        for_each_operand_impl!(self, visit_one, visit_many);
        Ok(())
    }

    pub fn print<'a>(&self, ptr_map: &'a PtrPrintMap, fun: Option<&'a FunctionPrinter>) -> InsnPrinter<'a> {
        InsnPrinter { inner: self.clone(), ptr_map, fun }
    }

    // TODO(Jacob): Model SP. ie, all allocations modify stack size but using the effect for stack modification feels excessive
    // TODO(Jacob): Add sideeffect failure bit
    fn effects_of(&self) -> Effect {
        // An allocation can run a GC that stops this Ractor at a VM barrier, where another Ractor can
        // invalidate an Invariant (e.g., by redefining a method). So, every instruction that may
        // allocate writes to PatchPoint as well as Allocator.
        const allocates: Effect = Effect::read_write(abstract_heaps::PC.union(abstract_heaps::Allocator), abstract_heaps::Allocator.union(abstract_heaps::PatchPoint));
        match &self {
            Insn::Comment { .. } => effects::Empty,
            Insn::Const { .. } => effects::Empty,
            Insn::Param { .. } => effects::Empty,
            Insn::LoadArg { .. } => effects::Empty,
            Insn::StringCopy { .. } => allocates,
            Insn::StringIntern { .. } => effects::Any,
            Insn::StringConcat { .. } => effects::Any,
            Insn::StringCoderange { .. } => Effect::read_write(abstract_heaps::Other, abstract_heaps::Other),
            Insn::StringGetbyte { .. } => Effect::read_write(abstract_heaps::Other, abstract_heaps::Empty),
            Insn::StringByteslice { .. } => allocates.union(Effect::read(abstract_heaps::Other)),
            Insn::StringSetbyteFixnum { .. } => effects::Any,
            Insn::StringAppend { .. } => effects::Any,
            Insn::StringAppendCodepoint { .. } => effects::Any,
            Insn::StringEqual { .. } => Effect::write(abstract_heaps::Empty),
            Insn::LoadFixnum { .. } => Effect::read_write(abstract_heaps::Other, abstract_heaps::Empty),
            Insn::ToRegexp { .. } => effects::Any,
            Insn::PutSpecialObject { .. } => effects::Any,
            Insn::ToArray { .. } => effects::Any,
            Insn::ToNewArray { .. } => effects::Any,
            Insn::NewArray { .. } => allocates,
            Insn::NewHash { elements, .. } => {
                // NewHash's operands may be hashed and compared for equality, which could have
                // side-effects. Empty hashes are definitely elidable.
                if elements.is_empty() {
                    allocates
                }
                else {
                    effects::Any
                }
            },
            Insn::NewRange { .. } => effects::Any,
            Insn::NewRangeFixnum { .. } => allocates,
            Insn::ArrayDup { .. } => allocates,
            Insn::ArrayHash { .. } => effects::Any,
            Insn::ArrayMax { .. } => effects::Any,
            Insn::ArrayMin { .. } => effects::Any,
            Insn::ArrayInclude { .. } => effects::Any,
            Insn::ArrayPackBuffer { .. } => effects::Any,
            Insn::DupArrayInclude { .. } => effects::Any,
            Insn::ArrayExtend { .. } => effects::Any,
            Insn::ArrayPush { .. } => effects::Any,
            Insn::ArrayAref { ..  } => Effect::read_write(abstract_heaps::Memory, abstract_heaps::Empty),
            Insn::ArrayArefChecked { ..  } => Effect::read_write(abstract_heaps::Memory, abstract_heaps::Empty),
            Insn::ArrayStore { .. } => effects::Any,
            Insn::ArrayPop { ..  } => effects::Any,
            Insn::ArrayLength { .. } => Effect::write(abstract_heaps::Empty),
            Insn::AdjustBounds { .. } => effects::Empty,
            Insn::HashAref { .. } => effects::Any,
            Insn::HashAset { .. } => effects::Any,
            Insn::HashDup { .. } => allocates,
            Insn::ObjectAlloc { .. } => effects::Any,
            Insn::ObjectAllocClass { .. } => allocates,
            Insn::Test { .. } => effects::Empty,
            Insn::IsMethodCfunc { .. } => effects::Any,
            Insn::IsBitEqual { .. } => effects::Empty,
            Insn::IsBitNotEqual { .. } => effects::Empty,
            Insn::BoxBool { .. } => effects::Empty,
            Insn::BoolNegate { .. } => effects::Empty,
            Insn::BoxFixnum { .. } => effects::Empty,
            Insn::UnboxFixnum { .. } => effects::Empty,
            Insn::FixnumAref { .. } => effects::Empty,
            Insn::Defined { .. } => effects::Any,
            Insn::GetConstant { .. } => effects::Any,
            Insn::GetConstantPath { .. } => effects::Any,
            Insn::IsBlockGiven { .. } => effects::Empty,
            Insn::FixnumBitCheck { .. } => effects::Empty,
            // IsA needs to read the class of the value and traverse the class hierarchy, which we model as reading from Memory.
            Insn::IsA { .. } => Effect::read_write(abstract_heaps::Memory, abstract_heaps::Empty),
            Insn::GetGlobal { .. } => effects::Any,
            Insn::SetGlobal { .. } => effects::Any,
            Insn::GetIvar { .. } => effects::Any,
            Insn::SetIvar { .. } => effects::Any,
            Insn::DefinedIvar { .. } => effects::Any,
            Insn::LoadPC { .. } => Effect::read_write(abstract_heaps::PC, abstract_heaps::Empty),
            Insn::LoadEC { .. } => effects::Empty,
            Insn::LoadSP { .. } => effects::Empty,
            // GetEP reads from the current frame pointer (abstract_heaps::Frame) and also traverses previous frames too.
            Insn::GetEP { .. } => Effect::read_write(abstract_heaps::Memory, abstract_heaps::Empty),
            Insn::LoadSelf { .. } => Effect::read_write(abstract_heaps::Frame, abstract_heaps::Empty),
            Insn::LoadField { .. } => Effect::read_write(abstract_heaps::Memory, abstract_heaps::Empty),
            Insn::StoreField { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Memory),
            // TODO: Refine CheckMatch effects by flag.
            Insn::CheckMatch { .. } => effects::Any,
            // WriteBarrier can write to object flags and mark bits in Allocator memory.
            // This is why WriteBarrier writes to the "Memory" effect. We do not yet have a more granular specialization for flags
            Insn::WriteBarrier { .. } => Effect::read_write(abstract_heaps::Allocator, abstract_heaps::Allocator.union(abstract_heaps::Memory)),
            Insn::SetLocal { .. } => effects::Any,
            Insn::GetSpecialSymbol { .. } => effects::Any,
            Insn::GetSpecialNumber { .. } => effects::Any,
            Insn::GetClassVar { .. } => effects::Any,
            Insn::SetClassVar { .. } => effects::Any,
            Insn::IsBlockParamModified { .. } => effects::Empty,
            Insn::GetBlockParam { .. } => effects::Any,
            Insn::SymToProc { .. } => effects::Any,
            Insn::Snapshot { .. } => effects::Empty,
            Insn::Jump(_) => effects::Any,
            Insn::CondBranch { .. } => effects::Any,
            Insn::CondBranchHasType(insn)
                => Effect::read_write(
                    if insn.expected.is_subtype(types::Immediate) { abstract_heaps::Empty } else { abstract_heaps::Memory },
                    abstract_heaps::Control
                ),
            Insn::CondBranchTest { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::CCall { elidable, .. } => {
                // We only use a CCall for C functions that don't allocate. An elidable one must not
                // stop at a VM barrier at all, since we deduplicate and hoist PatchPoints across it.
                if *elidable {
                    Effect::write(abstract_heaps::Empty)
                }
                else {
                    effects::Any
                }
            },
            Insn::CCallWithFrame(insn) => {
                if insn.elidable {
                    Effect::write(abstract_heaps::Allocator.union(abstract_heaps::PatchPoint))
                }
                else {
                    effects::Any
                }
            },
            Insn::CCallVariadic(_) => effects::Any,
            Insn::Send { .. } => effects::Any,
            Insn::SendForward { .. } => effects::Any,
            Insn::InvokeSuper { .. } => effects::Any,
            Insn::InvokeSuperForward { .. } => effects::Any,
            Insn::InvokeBlock { .. } => effects::Any,
            Insn::InvokeBlockIfunc { .. } => effects::Any,
            Insn::SendDirect(_) => effects::Any,
            // TODO (nirvdrum 2026-05-28): Revisit when PushInlineFrame is
            // actually lightweight. The frame writes here pay for the spill
            // ceremony in the current full frame-push codegen. A lightweight
            // push that keeps caller state in SSA should drop Frame (and likely
            // most of Other) from the write set, and PopLightweightFrame could
            // collapse to Empty.
            //
            // Currently, spills caller PC, SP, locals, and stack and installs a
            // new CFP. It may side-exit on stack overflow. It does not allocate,
            // invalidate PatchPoint invariants, or set the interrupt flag, so
            // optimizations tracking those heaps can flow across an inlined call.
            Insn::PushInlineFrame { .. } => Effect::read_write(
                abstract_heaps::Memory,
                abstract_heaps::Frame
                    .union(abstract_heaps::Other)
                    .union(abstract_heaps::Control),
            ),
            // Restores SP/CFP and updates ec->cfp.
            // No side exit, no allocation, no PatchPoint invalidation, no interrupt flag write.
            Insn::PopInlineFrame { .. } => Effect::read_write(
                abstract_heaps::Empty,
                abstract_heaps::Other,
            ),
            Insn::InvokeBuiltin { .. } => effects::Any,
            Insn::EntryPoint { .. } => effects::Any,
            Insn::Return { .. } => effects::Any,
            Insn::Throw { .. } => effects::Any,
            Insn::FixnumAdd { .. } => effects::Empty,
            Insn::FixnumSub { .. } => effects::Empty,
            Insn::FixnumMult { .. } => effects::Empty,
            Insn::FixnumDiv { .. } => effects::Any,
            Insn::FixnumMod { .. } => effects::Any,
            Insn::UnboxFloat { .. }
            | Insn::UnboxRubyFloat { .. }
            | Insn::FixnumToF64 { .. }
            | Insn::F64BinOp { .. }
            | Insn::F64UnaryOp { .. }
            | Insn::F64Sin { .. }
            | Insn::F64Cos { .. }
            | Insn::F64Pow { .. }
            | Insn::F64BoolCmp { .. }
            | Insn::F64FixnumBoolCmp { .. } => effects::Empty,
            Insn::BoxFloat { .. } => allocates,
            Insn::F64GuardNonnegative { .. }
            | Insn::F64ToFixnum { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::FixnumEq { .. } => effects::Empty,
            Insn::FixnumLt { .. } => effects::Empty,
            Insn::FixnumLe { .. } => effects::Empty,
            Insn::FixnumGt { .. } => effects::Empty,
            Insn::FixnumGe { .. } => effects::Empty,
            Insn::FixnumAnd { .. } => effects::Empty,
            Insn::FixnumOr { .. } => effects::Empty,
            Insn::FixnumXor { .. } => effects::Empty,
            Insn::IntAdd { .. } => effects::Empty,
            Insn::IntLt { .. } => effects::Empty,
            Insn::IntAnd { .. } => effects::Empty,
            Insn::IntOr { .. } => effects::Empty,
            Insn::FixnumLShift { .. } => effects::Empty,
            Insn::FixnumRShift { .. } => effects::Empty,
            Insn::AnyToString { .. } => effects::Any,
            Insn::FixnumToString { .. } => allocates,
            Insn::GuardType { guard_type, .. }
                => Effect::read_write(
                    if guard_type.is_subtype(types::Immediate) { abstract_heaps::Empty } else { abstract_heaps::Memory },
                    abstract_heaps::Control
                ),
            Insn::GuardBitEquals { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::GuardAnyBitSet { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::GuardNoBitsSet { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::GuardNotNull { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::GuardGreaterEq { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::GuardLess { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
            Insn::PatchPoint { .. } => Effect::read_write(abstract_heaps::PatchPoint, abstract_heaps::Control),
            Insn::SideExit { .. } => effects::Any,
            Insn::IncrCounter(_) => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Stats),
            Insn::IncrCounterPtr { .. } => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Stats),
            Insn::CheckInterrupts { .. } => Effect::read_write(abstract_heaps::InterruptFlag, abstract_heaps::Control),
            Insn::InvokeProc { .. } => effects::Any,
            Insn::InvokeBlockIseqDirect { .. } => effects::Any,
            Insn::RefineType { .. } => effects::Empty,
            Insn::Entries { .. } => effects::Any,
            Insn::BreakPoint | Insn::Unreachable => Effect::read_write(abstract_heaps::Empty, abstract_heaps::Control),
        }
    }

    /// Return true if we can safely omit the instruction. This occurs when one of the following
    /// conditions are met.
    /// 1. The instruction does not write anything.
    /// 2. The instruction only allocates, which writes to `Allocator` and `PatchPoint`, and writes
    ///    nothing else.
    /// The second condition covers the first, so we only need to check that `Allocator` and
    /// `PatchPoint` include everything the instruction writes.
    /// Note: These are restrictions on the `write` `EffectSet` only. Even instructions with
    /// `read: effects::Any` could potentially be omitted.
    fn is_elidable(&self) -> bool {
        // Comments intentionally have no semantic effect, but they are diagnostics that should
        // survive DCE so optimized HIR dumps retain the information callers inserted.
        if matches!(self, Insn::Comment { .. }) {
            return false;
        }

        abstract_heaps::Allocator.union(abstract_heaps::PatchPoint).includes(self.effects_of().write_bits())
    }

    fn counts_against_inlining_budget(&self) -> bool {
        match self {
            // Don't count metadata-only instructions.
            Insn::Comment { .. }
            | Insn::IncrCounter { .. }
            | Insn::IncrCounterPtr { .. }
            | Insn::Snapshot { .. }
            | Insn::PatchPoint { .. }
            => false,
            _ => true,
        }
    }
}

/// Print adaptor for [`Insn`]. See [`PtrPrintMap`].
pub struct InsnPrinter<'a> {
    fun: Option<&'a FunctionPrinter<'a>>,
    inner: Insn,
    ptr_map: &'a PtrPrintMap,
}

impl<'a> InsnPrinter<'a> {
    /// Showing all the instructions without filtering?
    fn show_all(&self) -> bool {
        matches!(self.fun, Some(FunctionPrinter { display_snapshot_and_tp_patchpoints: true, .. }))
    }

    fn block_handler(&self, block: &BlockHandler) -> String {
        match block {
            BlockHandler::BlockArgProc(proc_id) => format!("&{proc_id}"),
            BlockHandler::SpecVal(specval) => format!("specval:{specval}"),
            BlockHandler::BlockIseq(blockiseq) => format!("{:p}", self.ptr_map.map_ptr(*blockiseq)),
            BlockHandler::BlockArg => "&block".to_string(),
        }
    }
}

fn get_local_var_id(iseq: IseqPtr, level: u32, ep_offset: LocalEPOffset) -> ID {
    let mut current_iseq = iseq;
    for _ in 0..level {
        current_iseq = unsafe { rb_get_iseq_body_parent_iseq(current_iseq) };
    }
    let local_idx = ep_offset.to_local_idx(current_iseq);
    unsafe { rb_zjit_local_id(current_iseq, local_idx.try_into().unwrap()) }
}

/// Get the name of a local variable given iseq, level, and ep_offset.
/// Returns
/// - `":name"` if iseq is available and name is a real identifier,
/// - `"<empty>"` for anonymous locals.
/// - `None` if iseq is not available.
///   (When `Insn` is printed in a panic/debug message the `Display::fmt` method is called, which can't access an iseq.)
///
/// This mimics local_var_name() from iseq.c.
fn get_local_var_name_for_printer(iseq: Option<IseqPtr>, level: u32, ep_offset: LocalEPOffset) -> Option<String> {
    let id = get_local_var_id(iseq?, level, ep_offset);

    if id_is_empty(id) {
        return Some(String::from("<empty>"));
    }

    Some(format!(":{}", id.contents_lossy()))
}


fn id_is_empty(id: ID) -> bool {
    id.0 == 0 || unsafe { rb_id2str(id) } == Qfalse
}

/// Construct a qualified method name for display/debug output.
/// Returns strings like "Array#length" for instance methods or "Foo.bar" for singleton methods.
pub(crate) fn qualified_method_name(class: VALUE, method_id: ID) -> String {
    let method_name = method_id.contents_lossy();
    // rb_zjit_singleton_class_p also checks if it's a class
    if unsafe { rb_zjit_singleton_class_p(class) } {
        let class_name = get_class_name(unsafe { rb_class_attached_object(class) });
        format!("{class_name}.{method_name}")
    } else {
        let class_name = get_class_name(class);
        format!("{class_name}#{method_name}")
    }
}

static REGEXP_FLAGS: &[(u32, &str)] = &[
    (ONIG_OPTION_MULTILINE, "MULTILINE"),
    (ONIG_OPTION_IGNORECASE, "IGNORECASE"),
    (ONIG_OPTION_EXTEND, "EXTENDED"),
    (ARG_ENCODING_FIXED, "FIXEDENCODING"),
    (ARG_ENCODING_NONE, "NOENCODING"),
];

impl<'a> std::fmt::Display for InsnPrinter<'a> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        macro_rules! write_separated {
            ($f:expr, $start:expr, $sep: expr, $vec:expr) => {
                {
                    let mut sep = $start;
                    for item in $vec {
                        write!($f, "{sep}{item}")?;
                        sep = $sep;
                    }
                }
            };
        }
        match &self.inner {
            Insn::Comment { message } => write!(f, "# {message}"),
            Insn::Const { val } => { write!(f, "Const {}", val.print(self.ptr_map)) }
            Insn::Param => { write!(f, "Param") }
            Insn::LoadArg { idx, id, .. } => { write!(f, "LoadArg :{id}@{idx}") }
            Insn::Entries { targets } => {
                write!(f, "Entries")?;
                write_separated!(f, " ", ", ", targets);
                Ok(())
            }
            Insn::NewArray { elements, .. } => {
                write!(f, "NewArray")?;
                write_separated!(f, " ", ", ", elements);
                Ok(())
            }
            Insn::ArrayAref { array, index, .. } => {
                write!(f, "ArrayAref {array}, {index}")
            }
            Insn::ArrayArefChecked { array, index, length } => {
                write!(f, "ArrayArefChecked {array}, {index}, {length}")
            }
            Insn::ArrayStore { array, index, val, .. } => {
                write!(f, "ArrayStore {array}, {index}, {val}")
            }
            Insn::ArrayPop { array, .. } => {
                write!(f, "ArrayPop {array}")
            }
            Insn::ArrayLength { array } => {
                write!(f, "ArrayLength {array}")
            }
            Insn::AdjustBounds { index, length } => {
                write!(f, "AdjustBounds {index}, {length}")
            }
            Insn::NewHash { elements, .. } => {
                write!(f, "NewHash")?;
                let mut prefix = " ";
                for chunk in elements.chunks(2) {
                    if let [key, value] = chunk {
                        write!(f, "{prefix}{key}: {value}")?;
                        prefix = ", ";
                    }
                }
                Ok(())
            }
            Insn::NewRange { low, high, flag, .. } => {
                write!(f, "NewRange {low} {flag} {high}")
            }
            Insn::NewRangeFixnum { low, high, flag, .. } => {
                write!(f, "NewRangeFixnum {low} {flag} {high}")
            }
            Insn::ArrayMax { elements, .. } => {
                write!(f, "ArrayMax")?;
                write_separated!(f, " ", ", ", elements);
                Ok(())
            }
            Insn::ArrayMin { elements, .. } => {
                write!(f, "ArrayMin")?;
                write_separated!(f, " ", ", ", elements);
                Ok(())
            }
            Insn::ArrayHash { elements, .. } => {
                write!(f, "ArrayHash")?;
                write_separated!(f, " ", ", ", elements);
                Ok(())
            }
            Insn::ArrayInclude { elements, target, .. } => {
                write!(f, "ArrayInclude")?;
                write_separated!(f, " ", ", ", elements);
                write!(f, " | {target}")
            }
            Insn::ArrayPackBuffer { elements, fmt, buffer, .. } => {
                write!(f, "ArrayPackBuffer ")?;
                for element in elements {
                    write!(f, "{element}, ")?;
                }
                write!(f, "fmt: {fmt}")?;
                if let Some(buffer) = buffer {
                    write!(f, ", buf: {buffer}")?;
                }
                Ok(())
            }
            Insn::DupArrayInclude { ary, target, .. } => {
                write!(f, "DupArrayInclude {} | {}", ary.print(self.ptr_map), target)
            }
            Insn::ArrayDup { val, .. } => { write!(f, "ArrayDup {val}") }
            Insn::HashDup { val, .. } => { write!(f, "HashDup {val}") }
            Insn::HashAref { hash, key, .. } => { write!(f, "HashAref {hash}, {key}")}
            Insn::HashAset { hash, key, val, .. } => { write!(f, "HashAset {hash}, {key}, {val}")}
            Insn::ObjectAlloc { val, .. } => { write!(f, "ObjectAlloc {val}") }
            &Insn::ObjectAllocClass { class, .. } => {
                let class_name = get_class_name(class);
                write!(f, "ObjectAllocClass {class_name}:{}", class.print(self.ptr_map))
            }
            Insn::StringCopy { val, .. } => { write!(f, "StringCopy {val}") }
            Insn::StringConcat { strings, .. } => {
                write!(f, "StringConcat")?;
                write_separated!(f, " ", ", ", strings);
                Ok(())
            }
            Insn::StringCoderange { string, cached } => {
                write!(f, "StringCoderange {string}, {cached}")
            }
            Insn::StringGetbyte { string, index, .. } => {
                write!(f, "StringGetbyte {string}, {index}")
            }
            Insn::StringByteslice { string, beg, len, .. } => {
                write!(f, "StringByteslice {string}, {beg}, {len}")
            }
            Insn::StringSetbyteFixnum { string, index, value, .. } => {
                write!(f, "StringSetbyteFixnum {string}, {index}, {value}")
            }
            Insn::StringAppend { recv, other, .. } => {
                write!(f, "StringAppend {recv}, {other}")
            }
            Insn::StringAppendCodepoint { recv, other, .. } => {
                write!(f, "StringAppendCodepoint {recv}, {other}")
            }
            Insn::StringEqual { left, right } => {
                write!(f, "StringEqual {left}, {right}")
            }
            Insn::LoadFixnum { ptr, num_bytes, byteswap } => {
                let byteswap = if *byteswap { " byteswap" } else { "" };
                write!(f, "LoadFixnum {ptr}, {num_bytes}{byteswap}")
            }
            Insn::ToRegexp { values, opt, .. } => {
                write!(f, "ToRegexp")?;
                write_separated!(f, " ", ", ", values);

                let opt = *opt as u32;
                if opt != 0 {
                    write!(f, ", ")?;
                    let mut sep = "";
                    for (flag, name) in REGEXP_FLAGS {
                        if opt & flag != 0 {
                            write!(f, "{sep}{name}")?;
                            sep = "|";
                        }
                    }
                }

                Ok(())
            }
            Insn::Test { val } => { write!(f, "Test {val}") }
            Insn::IsMethodCfunc { val, cd, .. } => { write!(f, "IsMethodCFunc {val}, :{}", ruby_call_method_name(*cd)) }
            Insn::IsBitEqual { left, right } => write!(f, "IsBitEqual {left}, {right}"),
            Insn::IsBitNotEqual { left, right } => write!(f, "IsBitNotEqual {left}, {right}"),
            Insn::BoxBool { val } => write!(f, "BoxBool {val}"),
            Insn::BoolNegate { val } => write!(f, "BoolNegate {val}"),
            Insn::BoxFixnum { val, .. } => write!(f, "BoxFixnum {val}"),
            Insn::UnboxFixnum { val } => write!(f, "UnboxFixnum {val}"),
            Insn::FixnumAref { recv, index } => write!(f, "FixnumAref {recv}, {index}"),
            Insn::Jump(target) => { write!(f, "Jump {target}") }
            Insn::CondBranch { val, if_true, if_false } => { write!(f, "CondBranch {val}, {if_true}, {if_false}") },
            Insn::CondBranchTest { val, if_true, if_false } => { write!(f, "CondBranchTest {val}, {if_true}, {if_false}") },
            Insn::CondBranchHasType(insn) => {
                let CondBranchHasTypeData { val, expected, if_true, if_false } = &**insn;
                write!(f, "CondBranchHasType {val}, {}, {if_true}, {if_false}", expected.print(self.ptr_map))
            },
            Insn::SendDirect(insn) => {
                let SendDirectData { recv, cme, iseq, args, block, jit_entry_idx, .. } = &**insn;
                let block = match block {
                    Some(block) => self.block_handler(block),
                    None => format!("{:p}", ptr::null::<u8>()),
                };
                let method_name = unsafe { (**cme).called_id };
                write!(f, "SendDirect {recv}, {block}, :{method_name} ({:?})", self.ptr_map.map_ptr(*iseq))?;
                if *jit_entry_idx != 0 {
                    write!(f, ", jit_entry_idx={jit_entry_idx}")?;
                }
                write_separated!(f, ", ", ", ", args);
                Ok(())
            }
            Insn::PushInlineFrame { recv, iseq, cme, num_args, block, captured, .. } => {
                if let Some(captured) = captured {
                    write!(f, "PushInlineFrame <block>, {recv} ({:?})", self.ptr_map.map_ptr(*iseq))?;
                    write!(f, ", captured={captured}")?;
                } else {
                    let method_name = unsafe { (**cme).called_id };
                    write!(f, "PushInlineFrame :{method_name}, {recv} ({:?})", self.ptr_map.map_ptr(*iseq))?;
                }
                write!(f, ", num_args={num_args}")?;
                if let Some(block) = block {
                    write!(f, ", block={}", self.block_handler(block))?;
                }
                Ok(())
            }
            Insn::PopInlineFrame { .. } => {
                write!(f, "PopInlineFrame")
            }
            Insn::Send { recv, cd, args, block, reason, .. } => {
                // For tests, we want to check HIR snippets textually. Addresses change
                // between runs, making tests fail. Instead, pick an arbitrary hex value to
                // use as a "pointer" so we can check the rest of the HIR.
                match *block {
                    Some(BlockHandler::BlockIseq(blockiseq)) =>
                        write!(f, "Send {recv}, {:p}, :{}", self.ptr_map.map_ptr(blockiseq), ruby_call_method_name(*cd))?,
                    Some(BlockHandler::BlockArg) =>
                        write!(f, "Send {recv}, &block, :{}", ruby_call_method_name(*cd))?,
                    Some(BlockHandler::BlockArgProc(_) | BlockHandler::SpecVal(_)) =>
                        unreachable!("BlockArgProc and SpecVal are not sent through Send"),
                    None =>
                        write!(f, "Send {recv}, :{}", ruby_call_method_name(*cd))?,
                }
                write_separated!(f, ", ", ", ", args);
                write!(f, " # SendFallbackReason: {reason}")?;
                Ok(())
            }
            Insn::SendForward { recv, cd, args, blockiseq, reason, .. } => {
                write!(f, "SendForward {recv}, {:p}, :{}", self.ptr_map.map_ptr(*blockiseq), ruby_call_method_name(*cd))?;
                write_separated!(f, ", ", ", ", args);
                write!(f, " # SendFallbackReason: {reason}")?;
                Ok(())
            }
            Insn::InvokeSuper { recv, blockiseq, args, reason, .. } => {
                write!(f, "InvokeSuper {recv}, {:p}", self.ptr_map.map_ptr(*blockiseq))?;
                write_separated!(f, ", ", ", ", args);
                write!(f, " # SendFallbackReason: {reason}")?;
                Ok(())
            }
            Insn::InvokeSuperForward { recv, blockiseq, args, reason, .. } => {
                write!(f, "InvokeSuperForward {recv}, {:p}", self.ptr_map.map_ptr(*blockiseq))?;
                write_separated!(f, ", ", ", ", args);
                write!(f, " # SendFallbackReason: {reason}")?;
                Ok(())
            }
            Insn::InvokeBlock { args, reason, .. } => {
                write!(f, "InvokeBlock")?;
                write_separated!(f, " ", ", ", args);
                write!(f, " # SendFallbackReason: {reason}")?;
                Ok(())
            }
            Insn::InvokeBlockIfunc { block_handler, args, .. } => {
                write!(f, "InvokeBlockIfunc {block_handler}")?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            }
            Insn::InvokeProc { recv, args, .. } => {
                write!(f, "InvokeProc {recv}")?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            }
            Insn::InvokeBlockIseqDirect { iseq, captured, args, .. } => {
                write!(f, "InvokeBlockIseqDirect ({:?}), {captured}", self.ptr_map.map_ptr(*iseq))?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            }
            Insn::InvokeBuiltin { bf, args, leaf, .. } => {
                let bf_name = unsafe { CStr::from_ptr((**bf).name) }.to_str().unwrap();
                write!(f, "InvokeBuiltin{} {}",
                           if *leaf { " leaf" } else { "" },
                           // e.g. Code that use `Primitive.cexpr!`. From BUILTIN_INLINE_PREFIX.
                           if bf_name.starts_with("_bi") { "<inline_expr>" } else { bf_name })?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            }
            &Insn::EntryPoint { jit_entry_idx: Some(idx) } => write!(f, "EntryPoint JIT({idx})"),
            &Insn::EntryPoint { jit_entry_idx: None } => write!(f, "EntryPoint interpreter"),
            Insn::Return { val } => { write!(f, "Return {val}") }
            Insn::FixnumAdd  { left, right, .. } => { write!(f, "FixnumAdd {left}, {right}") },
            Insn::FixnumSub  { left, right, .. } => { write!(f, "FixnumSub {left}, {right}") },
            Insn::FixnumMult { left, right, .. } => { write!(f, "FixnumMult {left}, {right}") },
            Insn::FixnumDiv  { left, right, .. } => { write!(f, "FixnumDiv {left}, {right}") },
            Insn::FixnumMod  { left, right, .. } => { write!(f, "FixnumMod {left}, {right}") },
            Insn::UnboxFloat { val } => { write!(f, "UnboxFloat {val}") },
            Insn::UnboxRubyFloat { val } => { write!(f, "UnboxRubyFloat {val}") },
            Insn::FixnumToF64 { val } => { write!(f, "FixnumToF64 {val}") },
            Insn::BoxFloat { val, .. } => { write!(f, "BoxFloat {val}") },
            Insn::F64BinOp { op, left, right } => { write!(f, "F64BinOp::{op:?} {left}, {right}") },
            Insn::F64UnaryOp { op, val } => { write!(f, "F64UnaryOp::{op:?} {val}") },
            Insn::F64Sin { val } => { write!(f, "F64Sin {val}") },
            Insn::F64Cos { val } => { write!(f, "F64Cos {val}") },
            Insn::F64Pow { left, right } => { write!(f, "F64Pow {left}, {right}") },
            Insn::F64GuardNonnegative { val, .. } => { write!(f, "F64GuardNonnegative {val}") },
            Insn::F64BoolCmp { op, left, right } => { write!(f, "F64BoolCmp::{op:?} {left}, {right}") },
            Insn::F64FixnumBoolCmp { op, left, right } => { write!(f, "F64FixnumBoolCmp::{op:?} {left}, {right}") },
            Insn::F64ToFixnum { val, .. } => { write!(f, "F64ToFixnum {val}") },
            Insn::FixnumEq   { left, right, .. } => { write!(f, "FixnumEq {left}, {right}") },
            Insn::FixnumLt   { left, right, .. } => { write!(f, "FixnumLt {left}, {right}") },
            Insn::FixnumLe   { left, right, .. } => { write!(f, "FixnumLe {left}, {right}") },
            Insn::FixnumGt   { left, right, .. } => { write!(f, "FixnumGt {left}, {right}") },
            Insn::FixnumGe   { left, right, .. } => { write!(f, "FixnumGe {left}, {right}") },
            Insn::FixnumAnd  { left, right, .. } => { write!(f, "FixnumAnd {left}, {right}") },
            Insn::FixnumOr   { left, right, .. } => { write!(f, "FixnumOr {left}, {right}") },
            Insn::FixnumXor  { left, right, .. } => { write!(f, "FixnumXor {left}, {right}") },
            Insn::IntAdd     { left, right } => { write!(f, "IntAdd {left}, {right}") },
            Insn::IntLt      { left, right } => { write!(f, "IntLt {left}, {right}") },
            Insn::IntAnd     { left, right } => { write!(f, "IntAnd {left}, {right}") },
            Insn::IntOr      { left, right } => { write!(f, "IntOr {left}, {right}") },
            Insn::FixnumLShift { left, shift_amount, .. } => { write!(f, "FixnumLShift {left}, {shift_amount}") },
            Insn::FixnumRShift { left, shift_amount } => { write!(f, "FixnumRShift {left}, {shift_amount}") },
            Insn::GuardType { val, guard_type, recompile, .. } => {
                write!(f, "GuardType {val}, {}", guard_type.print(self.ptr_map))?;
                if recompile.is_some() {
                    write!(f, " recompile")?;
                }
                return Ok(())
            },
            Insn::RefineType { val, new_type, .. } => { write!(f, "RefineType {val}, {}", new_type.print(self.ptr_map)) },
            Insn::GuardBitEquals { val, expected, recompile, .. } => {
                write!(f, "GuardBitEquals {val}, {}", expected.print(self.ptr_map))?;
                if recompile.is_some() {
                    write!(f, " recompile")?;
                }
                return Ok(())
            },
            Insn::GuardAnyBitSet { val, mask, mask_name, recompile, .. } => {
                let mask = mask.print(self.ptr_map);
                let recompile = if recompile.is_some() { " recompile" } else { "" };
                if let Some(name) = mask_name {
                    write!(f, "GuardAnyBitSet {val}, {name}={mask}{recompile}")
                } else {
                    write!(f, "GuardAnyBitSet {val}, {mask}{recompile}")
                }
            },
            Insn::GuardNoBitsSet { val, mask, mask_name: Some(name), .. } => { write!(f, "GuardNoBitsSet {val}, {name}={}", mask.print(self.ptr_map)) },
            Insn::GuardNoBitsSet { val, mask, .. } => { write!(f, "GuardNoBitsSet {val}, {}", mask.print(self.ptr_map)) },
            Insn::GuardNotNull { val, .. } => { write!(f, "GuardNotNull {val}") },
            Insn::GuardLess { left, right, .. } => write!(f, "GuardLess {left}, {right}"),
            Insn::GuardGreaterEq { left, right, .. } => write!(f, "GuardGreaterEq {left}, {right}"),
            &Insn::GetBlockParam { level, ep_offset, state, .. } => {
                let iseq = self.fun.map(|fun| fun.fun.frame_state_iseq(state));
                let name = get_local_var_name_for_printer(iseq, level, ep_offset)
                    .map_or(String::new(), |x| format!("{x}, "));
                write!(f, "GetBlockParam {name}l{level}, EP@{ep_offset}")
            },
            Insn::PatchPoint { invariant, state } => {
                write!(f, "PatchPoint {}", invariant.print(self.ptr_map))?;
                if self.show_all() {
                    write!(f, ", {}", state)?;
                }
                Ok(())
            }
            &Insn::SymToProc { level, ep_offset, state, .. } => {
                let iseq = self.fun.map(|fun| fun.fun.frame_state_iseq(state));
                let name = get_local_var_name_for_printer(iseq, level, ep_offset)
                    .map_or(String::new(), |x| format!("{x}, "));
                write!(f, "SymToProc {name}l{level}, EP@{ep_offset}")
            },
            Insn::GetConstant { klass, id, allow_nil, .. } => {
                write!(f, "GetConstant {klass}, :{}, {allow_nil}", id.contents_lossy())
            }
            Insn::GetConstantPath { ic, .. } => { write!(f, "GetConstantPath {:p}", self.ptr_map.map_ptr(*ic)) },
            Insn::IsBlockGiven { block_handler } => { write!(f, "IsBlockGiven {block_handler}") },
            Insn::FixnumBitCheck {val, index} => { write!(f, "FixnumBitCheck {val}, {index}") },
            Insn::CCall { cfunc, recv, args, name, owner, return_type: _, elidable: _ } => {
                let display_name = if *owner == Qnil { name.contents_lossy().to_string() } else { qualified_method_name(*owner, *name) };
                write!(f, "CCall {recv}, :{}@{:p}", display_name, self.ptr_map.map_ptr(*cfunc))?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            },
            Insn::CCallWithFrame(insn) => {
                let CCallWithFrameData { cfunc, recv, args, name, cme, block, .. } = &**insn;
                write!(f, "CCallWithFrame {recv}, :{}@{:p}", qualified_method_name(unsafe { (**cme).owner }, *name), self.ptr_map.map_ptr(*cfunc))?;
                write_separated!(f, ", ", ", ", args);
                if let Some(block) = block {
                    write!(f, ", block={}", self.block_handler(block))?;
                }
                Ok(())
            },
            Insn::CCallVariadic(insn) => {
                let CCallVariadicData { cfunc, recv, args, name, cme, .. } = &**insn;
                write!(f, "CCallVariadic {recv}, :{}@{:p}", qualified_method_name(unsafe { (**cme).owner }, *name), self.ptr_map.map_ptr(*cfunc))?;
                write_separated!(f, ", ", ", ", args);
                Ok(())
            },
            Insn::IncrCounterPtr { .. } => write!(f, "IncrCounterPtr"),
            Insn::Snapshot { state } => write!(f, "Snapshot {}", state.print(self.ptr_map)),
            Insn::Defined { op_type, v, .. } => {
                // op_type (enum defined_type) printing logic from iseq.c.
                // Not sure why rb_iseq_defined_string() isn't exhaustive.
                write!(f, "Defined ")?;
                let op_type = *op_type;
                if op_type == DEFINED_FUNC {
                    write!(f, "func")?;
                } else if op_type == DEFINED_REF {
                    write!(f, "ref")?;
                } else if op_type == DEFINED_CONST_FROM {
                    write!(f, "constant-from")?;
                } else {
                    write!(f, "{}", String::from_utf8_lossy(unsafe { rb_iseq_defined_string(op_type).as_rstring_byte_slice().unwrap() }))?;
                };
                write!(f, ", {v}")
            }
            Insn::DefinedIvar { self_val, id, .. } => write!(f, "DefinedIvar {self_val}, :{}", id.contents_lossy()),
            Insn::GetIvar { self_val, id, .. } => write!(f, "GetIvar {self_val}, :{}", id.contents_lossy()),
            Insn::CheckMatch { target, pattern, flag, .. } => {
                const TYPE_MASK: u32 = 0x03;
                const ARRAY_FLAG: u32 = 0x04;

                let match_type = match *flag & TYPE_MASK {
                    VM_CHECKMATCH_TYPE_WHEN => "WHEN",
                    VM_CHECKMATCH_TYPE_CASE => "CASE",
                    VM_CHECKMATCH_TYPE_RESCUE => "RESCUE",
                    _ => return write!(f, "CheckMatch {target}, {pattern}, {flag}"),
                };
                let flag = if *flag & ARRAY_FLAG != 0 {
                    format!("{match_type}|ARRAY")
                } else {
                    match_type.to_string()
                };
                write!(f, "CheckMatch {target}, {pattern}, {flag}")
            }
            Insn::LoadPC => write!(f, "LoadPC"),
            Insn::LoadEC => write!(f, "LoadEC"),
            Insn::LoadSP => write!(f, "LoadSP"),
            &Insn::GetEP { level } => write!(f, "GetEP {level}"),
            Insn::LoadSelf => write!(f, "LoadSelf"),
            &Insn::LoadField { recv, id, offset, return_type: _, num_bits: _ } => {
                write!(f, "LoadField {recv}, :{id}@{:#x}", self.ptr_map.map_offset(offset))
            }
            &Insn::StoreField { recv, id, offset, val, num_bits: _ } => write!(f, "StoreField {recv}, :{id}@{:#x}, {val}", self.ptr_map.map_offset(offset)),
            &Insn::WriteBarrier { recv, val } => write!(f, "WriteBarrier {recv}, {val}"),
            Insn::SetIvar { self_val, id, val, .. } => write!(f, "SetIvar {self_val}, :{}, {val}", id.contents_lossy()),
            Insn::GetGlobal { id, .. } => write!(f, "GetGlobal :{}", id.contents_lossy()),
            Insn::SetGlobal { id, val, .. } => write!(f, "SetGlobal :{}, {val}", id.contents_lossy()),
            &Insn::IsBlockParamModified { flags } => {
                write!(f, "IsBlockParamModified {flags}")
            },
            &Insn::SetLocal { val, level, ep_offset, state } => {
                let iseq = self.fun.map(|fun| fun.fun.frame_state_iseq(state));
                let name = get_local_var_name_for_printer(iseq, level, ep_offset).map_or(String::new(), |x| format!("{x}, "));
                write!(f, "SetLocal {name}l{level}, EP@{ep_offset}, {val}")
            },
            Insn::GetSpecialSymbol { symbol_type, .. } => write!(f, "GetSpecialSymbol {symbol_type:?}"),
            Insn::GetSpecialNumber { nth, .. } => write!(f, "GetSpecialNumber {nth}"),
            Insn::GetClassVar { id, .. } => write!(f, "GetClassVar :{}", id.contents_lossy()),
            Insn::SetClassVar { id, val, .. } => write!(f, "SetClassVar :{}, {val}", id.contents_lossy()),
            Insn::ToArray { val, .. } => write!(f, "ToArray {val}"),
            Insn::ToNewArray { val, .. } => write!(f, "ToNewArray {val}"),
            Insn::ArrayExtend { left, right, .. } => write!(f, "ArrayExtend {left}, {right}"),
            Insn::ArrayPush { array, val, .. } => write!(f, "ArrayPush {array}, {val}"),
            Insn::StringIntern { val, .. } => { write!(f, "StringIntern {val}") },
            Insn::AnyToString { val, .. } => { write!(f, "AnyToString {val}") },
            Insn::FixnumToString { val, .. } => { write!(f, "FixnumToString {val}") },
            Insn::SideExit { reason, recompile, .. } => {
                if recompile.is_some() {
                    write!(f, "SideExit {reason} recompile")
                } else {
                    write!(f, "SideExit {reason}")
                }
            }
            Insn::PutSpecialObject { value_type, .. } => write!(f, "PutSpecialObject {value_type}"),
            Insn::Throw { throw_state, val, .. } => {
                write!(f, "Throw ")?;
                match throw_state & VM_THROW_STATE_MASK {
                    RUBY_TAG_NONE   => write!(f, "TAG_NONE"),
                    RUBY_TAG_RETURN => write!(f, "TAG_RETURN"),
                    RUBY_TAG_BREAK  => write!(f, "TAG_BREAK"),
                    RUBY_TAG_NEXT   => write!(f, "TAG_NEXT"),
                    RUBY_TAG_RETRY  => write!(f, "TAG_RETRY"),
                    RUBY_TAG_REDO   => write!(f, "TAG_REDO"),
                    RUBY_TAG_RAISE  => write!(f, "TAG_RAISE"),
                    RUBY_TAG_THROW  => write!(f, "TAG_THROW"),
                    RUBY_TAG_FATAL  => write!(f, "TAG_FATAL"),
                    tag => write!(f, "{tag}")
                }?;
                if throw_state & VM_THROW_NO_ESCAPE_FLAG != 0 {
                    write!(f, "|NO_ESCAPE")?;
                }
                write!(f, ", {val}")
            }
            Insn::IncrCounter(counter) => write!(f, "IncrCounter {counter:?}"),
            Insn::CheckInterrupts { .. } => write!(f, "CheckInterrupts"),
            Insn::IsA { val, class } => write!(f, "IsA {val}, {class}"),
            Insn::BreakPoint => write!(f, "BreakPoint"),
            Insn::Unreachable => write!(f, "Unreachable"),
        }
    }
}

impl std::fmt::Display for Insn {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        self.print(&PtrPrintMap::identity(), None).fmt(f)
    }
}

/// A basic block in a [`Function`].
#[derive(Default, Debug)]
pub struct Block {
    /// The index of the first YARV instruction for the Block in the ISEQ
    pub insn_idx: u32,
    params: Vec<InsnId>,
    insns: Vec<InsnId>,
}

impl Block {
    /// Return an iterator over params
    pub fn params(&self) -> Iter<'_, InsnId> {
        self.params.iter()
    }

    /// Return an iterator over insns
    pub fn insns(&self) -> Iter<'_, InsnId> {
        self.insns.iter()
    }
}

/// Pretty printer for [`Function`].
pub struct FunctionPrinter<'a> {
    fun: &'a Function,
    display_snapshot_and_tp_patchpoints: bool,
    ptr_map: PtrPrintMap,
}

impl<'a> FunctionPrinter<'a> {
    pub fn without_snapshot(fun: &'a Function) -> Self {
        let mut ptr_map = PtrPrintMap::identity();
        if cfg!(test) {
            ptr_map.map_ptrs = true;
        }
        Self { fun, display_snapshot_and_tp_patchpoints: false, ptr_map }
    }

    pub fn with_snapshot(fun: &'a Function) -> FunctionPrinter<'a> {
        let mut printer = Self::without_snapshot(fun);
        printer.display_snapshot_and_tp_patchpoints = true;
        printer
    }
}

/// Write a HIR dump to the file given by --zjit-dump-hir=some_directory, or to stdout if no path
/// was given.
fn print_hir_dump(label: &str, body: &dyn std::fmt::Display) {
    match crate::options::get_option_ref!(dump_hir_file) {
        Some(path) => {
            use std::io::Write;
            let result = std::fs::OpenOptions::new().create(true).append(true).open(path)
                .and_then(|mut file| writeln!(file, "{label}:\n{body}"));
            if let Err(e) = result {
                eprintln!("ZJIT: Failed to write HIR dump to '{}': {}", path.display(), e);
            }
        }
        None => println!("{label}:\n{body}"),
    }
}

/// Union-Find (Disjoint-Set) is a data structure for managing disjoint sets that has an interface
/// of two operations:
///
/// * find (what set is this item part of?)
/// * union (join these two sets)
///
/// Union-Find identifies sets by their *representative*, which is some chosen element of the set.
/// This is implemented by structuring each set as its own graph component with the representative
/// pointing at nothing. For example:
///
/// * A -> B -> C
/// * D -> E
///
/// This represents two sets `C` and `E`, with three and two members, respectively. In this
/// example, `find(A)=C`, `find(C)=C`, `find(D)=E`, and so on.
///
/// To union sets, call `make_equal_to` on any set element. That is, `make_equal_to(A, D)` and
/// `make_equal_to(B, E)` have the same result: the two sets are joined into the same graph
/// component. After this operation, calling `find` on any element will return `E`.
///
/// This is a useful data structure in compilers because it allows in-place rewriting without
/// linking/unlinking instructions and without replacing all uses. When calling `make_equal_to` on
/// any instruction, all of its uses now implicitly point to the replacement.
///
/// This does mean that pattern matching and analysis of the instruction graph must be careful to
/// call `find` whenever it is inspecting an instruction (or its operands). If not, this may result
/// in missing optimizations.
#[derive(Debug)]
struct UnionFind<T: Copy + Into<usize>> {
    forwarded: Vec<T>,
}

impl<T: Copy + Into<usize> + PartialEq + std::convert::From<usize>> UnionFind<T> {
    fn new() -> UnionFind<T> {
        UnionFind { forwarded: vec![] }
    }

    /// Private. Return the internal representation of the forwarding pointer for a given element.
    fn at(&self, idx: T) -> T {
        self.forwarded.get(idx.into()).unwrap_or(&idx).to_owned()
    }

    /// Private. Set the internal representation of the forwarding pointer for the given element
    /// `idx`. Extend the internal vector if necessary.
    fn set(&mut self, idx: T, value: T) {
        if idx.into() >= self.forwarded.len() {
            for i in self.forwarded.len()..=idx.into() {
                self.forwarded.push(i.into());
            }
        }
        self.forwarded[idx.into()] = value;
    }

    /// Find the set representative for `insn`. Perform path compression at the same time to speed
    /// up further find operations. For example, before:
    ///
    /// `A -> B -> C`
    ///
    /// and after `find(A)`:
    ///
    /// ```text
    /// A -> C
    /// B ---^
    /// ```
    pub fn find(&mut self, insn: T) -> T {
        let result = self.find_const(insn);
        if result != insn {
            // Path compression
            self.set(insn, result);
        }
        result
    }

    /// Find the set representative for `insn` without doing path compression.
    fn find_const(&self, insn: T) -> T {
        let mut result = insn;
        loop {
            let found = self.at(result);
            if found == result { return found; }
            result = found;
        }
    }

    /// Union the two sets containing `insn` and `target` such that every element in `insn`s set is
    /// now part of `target`'s. Neither argument must be the representative in its set.
    pub fn make_equal_to(&mut self, insn: T, target: T) {
        let insn = self.find(insn);
        let target = self.find(target);
        self.set(insn, target);
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum ValidationError {
    BlockHasNoTerminator(BlockId),
    // The terminator and its actual position
    TerminatorNotAtEnd(BlockId, InsnId, usize),
    /// Expected length, actual length
    MismatchedBlockArity(BlockId, usize, usize),
    JumpTargetNotInRPO(BlockId),
    // The offending instruction, and the operand
    OperandNotDefined(BlockId, InsnId, InsnId),
    /// The offending block and instruction
    DuplicateInstruction(BlockId, InsnId),
    /// The offending instruction, its operand, expected type string, actual type string
    MismatchedOperandType(InsnId, InsnId, String, String),
    // There is an irreducible loop indicated by the backedge from the first block to the second
    // block.
    IrreducibleLoopEdge(BlockId, BlockId),
    MiscValidationError(InsnId, String),
}

/// Set of flags incompatible with direct sends to forwardable callees.
const FORWARDABLE_CALLEE_BLOCKERS: u32 =
    // `gen_send_iseq_direct` currently handles only the interpreter's `vm_call_iseq_forwardable`
    // fastpath case on forwardable ISEQs: pass non-`...` arguments to a `...` callee, which sets
    // the callinfo of non-`...` arguments into the callee's local variable `...`.
    //
    // On the other hand, that fastpath and `gen_send_iseq_direct` don't handle the VM_CALL_FORWARDING
    // case: pass `...` to a `...` callee, which sets the caller's callinfo into the callee's `...`
    // local variable. It needs to be specialized differently.
    VM_CALL_FORWARDING
    // We only support `def foo(...)` cases for now (`&block` is already stripped before `can_direct_send`).
    | VM_CALL_ARGS_SPLAT | VM_CALL_KW_SPLAT;

/// Check if we can emit SendDirect to the given ISEQ with the given arguments.
fn can_direct_send(iseq: *const rb_iseq_t, caller_args: &CallerArguments, has_block: bool, caller_splat: Option<CallerSplat>) -> Result<(), SendDirectFailure> {
    let mut complex_arg_counters = vec![];
    let mut count_failure = |counter| complex_arg_counters.push(counter);
    let params = unsafe { iseq.params() };

    use Counter::*;
    let forwardable = params.flags.forwardable();
    if forwardable && caller_args.flags & FORWARDABLE_CALLEE_BLOCKERS != 0
                                       { count_failure(complex_arg_pass_param_forwardable) }
    if params.flags.has_kwrest()  { count_failure(complex_arg_pass_param_kwrest) }

    // If the caller passes a block (literal or &block), we need to fall back to the
    // interpreter for two cases it handles that we don't:
    // 1. Methods with &nil reject blocks with ArgumentError
    // 2. Methods that don't use blocks emit "unused block" warnings
    if has_block && params.flags.accepts_no_block()
                                       { count_failure(complex_arg_pass_accepts_no_block) }
    if has_block && !params.flags.use_block()
                                       { count_failure(complex_arg_pass_does_not_use_block) }

    if !complex_arg_counters.is_empty() {
        return Err(SendDirectFailure::with_counters(
            ComplexArgPass,
            complex_arg_counters,
        ));
    }

    // A forwardable callee has a single `...` parameter that takes the caller's arguments, and its frame is
    // grown by exactly the call site's argument count, so none of the parameter matching below applies to it.
    if forwardable {
        // The forwarded values are copied below the callee's locals, so hold them to the same
        // u16 limit as the arguments of any other direct send.
        if u16::try_from(caller_args.original.len()).is_err() {
            return Err(SendDirectFailure::new(OperandTooLarge));
        }
        return Ok(());
    }

    let lead_num = params.lead_num;
    let opt_num = params.opt_num;
    let post_num = params.post_num;
    let kw_req_num = unsafe { rb_get_iseq_body_param_kw_required_num(iseq) };
    let kw_total_num = unsafe { rb_get_iseq_body_param_kw_num(iseq) };
    let caller_kw_count = caller_args.kwarg_count;
    let has_rest = params.flags.has_rest();
    let caller_positional = match caller_args.original.len().checked_sub(caller_kw_count) {
        Some(count) => count,
        None => {
            return Err(SendDirectFailure::new(ArgcParamMismatch));
        }
    };
    // A caller splat occupies one argument slot before expansion. Replace that
    // slot with its profiled length to get the effective positional argument count.
    let caller_positional = match caller_splat {
        None => caller_positional,
        Some(splat) => caller_positional - 1 + splat.length as usize,
    };

    // Match vm_args.c's setup_parameters_complex via args_kw_argv_to_hash:
    // keywords passed to a method with no keyword parameters can become one
    // positional hash before the argument count check.
    let keywords_as_positional_hash = caller_kw_count != 0 && !params.flags.has_kw() && !params.flags.has_kwrest();
    let effective_positional = caller_positional + usize::from(keywords_as_positional_hash);
    let caller_positional_i32 = match c_int::try_from(effective_positional) {
        Ok(argc) => argc,
        Err(_) => {
            return Err(SendDirectFailure::new(ArgcParamMismatch));
        }
    };
    let min_positional = lead_num + post_num;
    let positional_ok = if has_rest {
        (min_positional..).contains(&caller_positional_i32)
    } else {
        (min_positional..=min_positional + opt_num).contains(&caller_positional_i32)
    };
    if !positional_ok {
        return Err(SendDirectFailure::new(ArgcParamMismatch));
    }

    // Plain keyword-to-positional-hash is safe to synthesize below. Keep VM
    // dispatch for callee modes that need keyword-sensitive handling: **nil
    // rejection and ruby2_keywords flag preservation.
    if keywords_as_positional_hash
        && (params.flags.accepts_no_kwarg() || params.flags.ruby2_keywords())
    {
        return Err(SendDirectFailure::with_counters(
            ComplexArgPass,
            vec![complex_arg_pass_keyword_to_positional_hash],
        ));
    }

    // After keyword-to-positional-hash, SendDirect receives no keyword slots;
    // the caller keywords are represented by one extra positional Hash.
    let effective_keyword_count = if keywords_as_positional_hash { 0 } else { caller_kw_count };
    let keyword_ok = c_int::try_from(effective_keyword_count)
        .as_ref()
        .map(|argc| (kw_req_num..=kw_total_num).contains(argc))
        .unwrap_or(false);
    if !keyword_ok {
        return Err(SendDirectFailure::new(ArgcParamMismatch));
    }

    // Compute the final argc after keyword setup and rest packing:
    // send_argc = packed positional args + callee's total keywords (all kw slots are filled).
    // With *rest, SendDirect receives one rest-array slot instead of each rest
    // element, so cap positional argc at required/post + filled opts + rest slot.
    let passed_opt_num = (caller_positional_i32 - min_positional).min(opt_num) as usize;
    // Without *rest, use the converted positional count so the synthesized
    // keyword Hash is included in the SendDirect argument count.
    let send_positional_argc = if has_rest { min_positional as usize + passed_opt_num + 1 } else { effective_positional };
    let send_argc = send_positional_argc + kw_total_num as usize;

    // An inlined SendDirect records the packed argument count in PushInlineFrame's u16 operand.
    if u16::try_from(send_argc).is_err() {
        return Err(SendDirectFailure::new(OperandTooLarge));
    }

    Ok(())
}

/// Policy that controls how optimization passes generate code.
/// Determined at compile time based on the ISEQ's compilation history.
#[derive(Debug)]
struct CompilePolicy {
    /// When true, optimization passes should avoid generating guards that
    /// side-exit, and instead use fallback paths (e.g. C calls) on mismatch.
    /// Set when this is the final version of an ISEQ after recompilation.
    no_side_exits: bool,
}

#[derive(Debug, Clone, Copy)]
struct SetIvarSpec {
    profiled_type: ProfiledType,
    ivar_index: attr_index_t,
    next_shape: ShapeId,
}

impl CompilePolicy {
    fn new(iseq: *const rb_iseq_t) -> Self {
        // When a previous version was invalidated and we've reached the version
        // limit, avoid speculative optimizations that may side-exit.
        let no_side_exits = if iseq.is_null() {
            false
        } else {
            let payload = get_or_create_iseq_payload(iseq);
            payload.versions.iter().any(
                |v| unsafe { v.as_ref() }.is_invalidated()
            ) && payload.versions.len() + 1 >= max_iseq_versions()
        };
        Self { no_side_exits }
    }
}

/// A wrapper around [`InsnId`] that indicates the instruction's operands have been resolved.
#[derive(Debug, Clone, Copy)]
pub struct ResolvedInsnId(pub InsnId);

impl ResolvedInsnId {
    /// Return a mutable reference to the instruction at `insn_id` (after resolving via
    /// union-find). Assumes the operands are resolved through union-find already. Use
    /// [`Function::resolve`] to resolve operands before calling this.
    pub fn insn_mut(self, fun: &mut Function) -> &mut Insn {
        &mut fun.insns[self.0]
    }

    /// Return a reference to the instruction at `insn_id` (after resolving via union-find).
    /// Assumes the operands are resolved through union-find already. Use [`Function::resolve`] to
    /// resolve operands before calling this.
    pub fn insn(self, fun: &Function) -> &Insn {
        &fun.insns[self.0]
    }
}

/// A [`Function`], which is analogous to a Ruby ISeq, is a control-flow graph of [`Block`]s
/// containing instructions.
#[derive(Debug)]
pub struct Function {
    // ISEQ this function refers to
    iseq: *const rb_iseq_t,
    /// Whether previously, a function for this ISEQ was invalidated due to
    /// singleton class creation (violation of NoSingletonClass invariant).
    was_invalidated_for_singleton_class_creation: bool,
    /// Whether `self` is guaranteed to be a heap (non-immediate) object, from
    /// `rb_zjit_iseq_self_is_heap_object_p()`.
    self_is_heap_object: bool,
    /// Controls code generation strategy for optimization passes.
    policy: CompilePolicy,
    /// The types for the parameters of this function. They are copied to the type
    /// of entry block params after infer_types() fills Empty to all insn_types.
    param_types: Vec<Type>,

    insns: Vec<Insn>,
    union_find: std::cell::RefCell<UnionFind<InsnId>>,
    insn_types: Vec<Type>,
    blocks: Vec<Block>,
    /// Maps each runtime counter instruction to the send that emitted it.
    /// Remove them before retrying a send that stayed dynamic.
    send_counters: HashMap<InsnId, InsnId>,
    /// Superblock that targets all entry blocks. The sole root for RPO/dominator computation.
    pub entries_block: BlockId,
    /// Entry block for the interpreter
    entry_block: BlockId,
    /// Entry block for JIT-to-JIT calls. Length will be `opt_num+1`, for callers
    /// fulfilling `(0..=opt_num)` optional parameters.
    jit_entry_blocks: Vec<BlockId>,
    /// FrameState at the start of each of `jit_entry_blocks`, used to side-exit on stack overflow.
    jit_entry_states: Vec<FrameState>,
    profiles: Option<ProfileOracle>,
    /// Rough estimate for the number of (actually executable) instructions in the function. Does
    /// not count Snapshot, PatchPoint, etc.
    /// Currently updated by `infer_types` as a heuristic but that is not a guarantee.
    num_instructions: usize,
}

/// The kind of a value an ISEQ returns
enum IseqReturn {
    Value(VALUE),
    LocalVariable(u32),
    Receiver,
    // Builtin descriptor and return type
    InvokeLeafBuiltin(*const rb_builtin_function, Type),
}

/// Arguments and metadata prepared for lowering an ISEQ call to `SendDirect`.
struct SendDirectArgs {
    state: InsnId,
    args: Vec<InsnId>,
    jit_entry_idx: u16,
}

/// Caller Arguments as they appear on the original Send instruction.
struct CallerArguments<'a> {
    /// Argument values in the order stored by the original Send.
    original: &'a [InsnId],
    /// Call-site flags from the Send's callinfo.
    flags: u32,
    /// Explicit keyword metadata, or null when the caller has no keywords.
    kwarg: *const rb_callinfo_kwarg,
    /// Number of explicit keyword values at the end of `original`.
    kwarg_count: usize,
    /// Index of the caller splat array, when VM_CALL_ARGS_SPLAT is set.
    splat_arg_idx: Option<usize>,
}

impl<'a> CallerArguments<'a> {
    /// Decode callinfo metadata and locate the splat in the original Send arguments.
    /// Do this once per Send so builds for different splat lengths share the same layout.
    fn new(original: &'a [InsnId], ci: *const rb_callinfo) -> Self {
        let flags = unsafe { rb_vm_ci_flag(ci) };
        let kwarg = unsafe { rb_vm_ci_kwarg(ci) };
        let kwarg_count = if kwarg.is_null() {
            0
        } else {
            (unsafe { get_cikw_keyword_len(kwarg) }) as usize
        };
        let splat_arg_idx = if flags & VM_CALL_ARGS_SPLAT != 0 {
            // The splat array is the final positional operand, before explicit keyword values.
            Some(original.len() - kwarg_count - 1)
        } else {
            None
        };

        Self { original, flags, kwarg, kwarg_count, splat_arg_idx }
    }
}

/// Caller splat expansion selected for one SendDirect path.
#[derive(Clone, Copy)]
struct CallerSplat {
    /// Index of the splat array in the original Send argument vector.
    arg_idx: usize,
    /// HIR value that produces the splat array at runtime.
    array: InsnId,
    /// Profiled array length handled by this path.
    length: SplatLength,
}

/// One SendDirect argument before its HIR value is materialized.
enum SendDirectArg {
    /// A HIR value already present in the original Send argument vector.
    Existing(InsnId),
    /// An element to load from the caller splat array on the selected path.
    SplatElement {
        /// HIR value that produces the splat array.
        array: InsnId,
        /// Zero-based index of the element to load.
        index: SplatLength,
    },
    /// A Ruby value to materialize as a Const instruction on the selected path.
    Constant(VALUE),
    /// Explicit caller keywords to materialize as one positional Hash.
    KeywordHash(Vec<SendDirectArg>),
    /// Values to materialize as the Array passed to a callee rest parameter.
    RestArray(Vec<SendDirectArg>),
}

/// Side-effect-free SendDirect argument setup before HIR emission.
struct SendDirectCall {
    /// Argument slots in the shape expected by SendDirect.
    args: Vec<SendDirectArg>,
    /// Optional positional entry selected from the caller's argument count.
    jit_entry_idx: u16,
}

/// Why a SendDirect call could not be built, including feature counters that
/// should only be recorded when the caller keeps the dynamic fallback.
struct SendDirectFailure {
    reason: SendFallbackReason,
    counters: Vec<Counter>,
}

/// Call context in which SendDirect argument planning failed.
enum SendDirectFallbackContext {
    Send,
    Super,
}

impl SendDirectFailure {
    fn new(reason: SendFallbackReason) -> Self {
        Self { reason, counters: vec![] }
    }

    fn with_counters(reason: SendFallbackReason, counters: Vec<Counter>) -> Self {
        Self { reason, counters }
    }

    fn record(
        &self,
        function: &mut Function,
        block: BlockId,
        send_insn: InsnId,
        context: SendDirectFallbackContext,
    ) {
        for &counter in &self.counters {
            function.count_send(block, send_insn, counter);
        }
        let context_counter = match context {
            SendDirectFallbackContext::Send => Counter::send_direct_fallback_context_send,
            SendDirectFallbackContext::Super => Counter::send_direct_fallback_context_super,
        };
        function.count_send(block, send_insn, context_counter);
        function.set_dynamic_send_reason(send_insn, self.reason);
    }
}

unsafe extern "C" {
    fn rb_simple_iseq_p(iseq: IseqPtr) -> bool;
}

/// Return the ISEQ's return value if it consists of one simple instruction and leave.
fn iseq_get_return_value(iseq: IseqPtr, captured_opnd: Option<InsnId>, ci_flags: u32) -> Option<IseqReturn> {
    // Expect only two instructions and one possible operand
    // NOTE: If an ISEQ has an optional keyword parameter with a default value that requires
    // computation, the ISEQ will always have more than two instructions and won't be inlined.

    // Get the first two instructions
    let first_insn = iseq_opcode_at_idx(iseq, 0);
    let second_insn = iseq_opcode_at_idx(iseq, insn_len(first_insn as usize));

    // Extract the return value if known
    if second_insn != YARVINSN_leave {
        return None;
    }
    // Make sure the leave is the final instruction. Otherwise this is a
    // non-trivial ISEQ that should go through the general inliner.
    let iseq_size = unsafe { get_iseq_encoded_size(iseq) };
    if insn_len(first_insn as usize) + insn_len(second_insn as usize) != iseq_size {
        return None;
    }
    match first_insn {
        YARVINSN_getlocal_WC_0  => {
            // Accept only cases where only positional arguments are used by both the callee and the caller.
            // Keyword arguments may be specified by the callee or the caller but not used.
            if captured_opnd.is_some()
                // Equivalent to `VM_CALL_ARGS_SIMPLE - VM_CALL_KWARG - has_block_iseq`
                || ci_flags & (
                      VM_CALL_ARGS_SPLAT
                    | VM_CALL_KW_SPLAT
                    | VM_CALL_ARGS_BLOCKARG
                    | VM_CALL_FORWARDING
                ) != 0
                 {
                return None;
            }

            let ep_offset = LocalEPOffset::from_operand(unsafe { *rb_iseq_pc_at_idx(iseq, 1) });
            let local_idx = ep_offset.to_local_idx(iseq);

            if unsafe { rb_simple_iseq_p(iseq) } {
                return Some(IseqReturn::LocalVariable(local_idx.try_into().unwrap()));
            }

            // TODO(max): Support only_kwparam case where the local_idx is a positional parameter

            None
        }
        YARVINSN_putnil => Some(IseqReturn::Value(Qnil)),
        YARVINSN_putobject => Some(IseqReturn::Value(unsafe { *rb_iseq_pc_at_idx(iseq, 1) })),
        YARVINSN_putobject_INT2FIX_0_ => Some(IseqReturn::Value(VALUE::fixnum_from_usize(0))),
        YARVINSN_putobject_INT2FIX_1_ => Some(IseqReturn::Value(VALUE::fixnum_from_usize(1))),
        // We don't support invokeblock for now. Such ISEQs are likely not used by blocks anyway.
        YARVINSN_putself if captured_opnd.is_none() => Some(IseqReturn::Receiver),
        YARVINSN_opt_invokebuiltin_delegate_leave => {
            let pc = unsafe { rb_iseq_pc_at_idx(iseq, 0) };
            let bf: *const rb_builtin_function = get_arg(pc, 0).as_ptr();
            let argc = unsafe { (*bf).argc } as usize;
            if argc != 0 { return None; }
            let builtin_attrs = unsafe { rb_jit_iseq_builtin_attrs(iseq) };
            let leaf = builtin_attrs & BUILTIN_ATTR_LEAF != 0;
            if !leaf { return None; }
            // Check if this builtin is annotated
            let return_type = ZJITState::get_method_annotations()
                .get_builtin_return_type(bf);
            Some(IseqReturn::InvokeLeafBuiltin(bf, return_type))
        }
        _ => None,
    }
}

/// True if the `invokeblock` call flags permit dispatching the block directly, either to an
/// ISEQ block or to an ifunc block with `rb_vm_yield_with_cfunc`. Both take only positional
/// arguments. `VM_CALL_ARGS_BLOCKARG` never appears with `yield` since it's a syntax error.
fn can_direct_invoke_block(flags: u32) -> bool {
    (flags & (VM_CALL_ARGS_SPLAT | VM_CALL_KW_SPLAT | VM_CALL_KWARG | VM_CALL_ARGS_BLOCKARG)) == 0
}

/// Return true if `iseq` passes a literal block that may do a non-local `return`.
fn iseq_has_literal_block_with_return(iseq: IseqPtr) -> bool {
    use crate::codegen::iseq_any_insn;
    iseq_any_insn(iseq, |pc, opcode| opcode == YARVINSN_send && {
        let block_iseq: IseqPtr = unsafe { *pc.add(2) }.as_iseq();
        !block_iseq.is_null() && block_iseq_has_return(block_iseq)
    })
}

/// Return true if the block ISEQ may do a non-local `return`
fn block_iseq_has_return(iseq: IseqPtr) -> bool {
    crate::codegen::iseq_any_insn(iseq, |pc, opcode| opcode == YARVINSN_throw && {
        let throw_state = unsafe { *pc.add(1) }.as_u32();
        throw_state & VM_THROW_STATE_MASK == RUBY_TAG_RETURN && throw_state & VM_THROW_NO_ESCAPE_FLAG == 0
    })
}

/// Ok if `yield` with `argc` positional args can dispatch by inlining the block ISEQ
/// frame. The block must take the simple callee-setup path (`rb_simple_iseq_p`)
/// with an exact arity match, avoid arg0 auto-splat, and contain no `throw` (break /
/// non-local return) unless `allow_throw`. Anything else falls back to the generic
/// `invokeblock` dispatch, with the returned reason attached to the fallback instruction.
fn can_direct_invoke_block_iseq(iseq: IseqPtr, argc: usize, allow_throw: bool) -> Result<(), SendFallbackReason> {
    if !unsafe { rb_simple_iseq_p(iseq) } {
        return Err(InvokeBlockNotSpecialized);
    }
    let lead_num = unsafe { rb_get_iseq_body_param_lead_num(iseq) } as usize;
    if argc != lead_num {
        return Err(InvokeBlockNotSpecialized);
    }
    if argc == 1 && !unsafe { rb_get_iseq_flags_ambiguous_param0(iseq) } {
        return Err(InvokeBlockNotSpecialized);
    }
    if !allow_throw && crate::codegen::block_iseq_may_throw(iseq) {
        return Err(InvokeBlockNotSpecialized);
    }
    Ok(())
}

impl Function {
    fn new(iseq: *const rb_iseq_t) -> Function {
        Function {
            iseq,
            was_invalidated_for_singleton_class_creation: false,
            self_is_heap_object: !iseq.is_null() && unsafe { rb_zjit_iseq_self_is_heap_object_p(iseq) },
            policy: CompilePolicy::new(iseq),
            insns: vec![],
            insn_types: vec![],
            union_find: UnionFind::new().into(),
            blocks: vec![Block::default(), Block::default()],
            send_counters: HashMap::new(),
            entries_block: BlockId(0),
            entry_block: BlockId(1),
            jit_entry_blocks: vec![],
            jit_entry_states: vec![],
            param_types: vec![],
            profiles: None,
            num_instructions: 0,
        }
    }

    pub fn iseq(&self) -> *const rb_iseq_t {
        self.iseq
    }

    // Add an instruction to the function without adding it to any block
    fn new_insn(&mut self, insn: Insn) -> InsnId {
        let id = InsnId::from(self.insns.len());
        if insn.has_output() {
            self.insn_types.push(types::Any);
        } else {
            self.insn_types.push(types::Empty);
        }
        self.insns.push(insn);
        id
    }

    // Add an instruction to an SSA block
    pub fn push_insn(&mut self, block: BlockId, insn: Insn) -> InsnId {
        let is_param = matches!(insn, Insn::Param);
        let id = self.new_insn(insn);
        if is_param {
            self.blocks[block].params.push(id);
        } else {
            self.blocks[block].insns.push(id);
        }
        id
    }

    pub fn write_barrier(&mut self, block: BlockId, recv: InsnId, val: InsnId) {
        if !self.is_a(val, types::Immediate) {
            self.push_insn(block, Insn::WriteBarrier { recv, val });
        }
    }

    pub fn prepend_insn(&mut self, block: BlockId, insn: Insn) -> InsnId {
        assert!(!matches!(insn, Insn::Param), "Cannot prepend a Param instruction");
        let id = self.new_insn(insn);
        self.blocks[block].insns.insert(0, id);
        id
    }

    pub fn push_comment(&mut self, block: BlockId, message: String) -> InsnId {
        self.push_insn(block, Insn::Comment { message })
    }

    pub fn load_pc(&mut self, block: BlockId) -> InsnId {
        self.push_insn(block, Insn::LoadPC)
    }

    pub fn load_ec(&mut self, block: BlockId) -> InsnId {
        self.push_insn(block, Insn::LoadEC)
    }

    pub fn load_sp(&mut self, block: BlockId) -> InsnId {
        self.push_insn(block, Insn::LoadSP)
    }

    pub fn load_self(&mut self, block: BlockId) -> InsnId {
        self.push_insn(block, Insn::LoadSelf)
    }

    pub fn get_ep(&mut self, block: BlockId, level: u32) -> InsnId {
        self.push_insn(block, Insn::GetEP { level })
    }

    pub fn load_field(&mut self, block: BlockId, recv: InsnId, id: FieldName, offset: i32, return_type: Type) -> InsnId {
        let num_bits = return_type.num_bits();
        self.push_insn(block, Insn::LoadField { recv, id, offset, return_type, num_bits })
    }

    pub fn load_string_length(&mut self, block: BlockId, str: InsnId) -> InsnId {
        self.load_field(block, str, FieldName::len, RUBY_OFFSET_RSTRING_LEN, types::CInt64)
    }

    /// Load `captured->code.iseq` from a `struct rb_captured_block *`.
    fn load_captured_code_iseq(&mut self, block: BlockId, captured: InsnId) -> InsnId {
        let offset: i32 = std::mem::offset_of!(rb_captured_block, code).try_into().unwrap();
        self.load_field(block, captured, FieldName::code_iseq, offset, types::Iseq)
    }

    /// Untag an ISEQ block handler into its `struct rb_captured_block *`:
    /// captured = block_handler & ~0x3
    fn untag_block_handler(&mut self, block: BlockId, block_handler: InsnId) -> InsnId {
        let untag_mask = self.push_insn(block, Insn::Const { val: Const::CInt64(!0x3) });
        self.push_insn(block, Insn::IntAnd { left: block_handler, right: untag_mask })
    }

    /// Dispatch `yield` to a known ISEQ block without guarding tag or ISEQ. When the enclosing method is
    /// inlined and the caller passed a literal block, [`Insn::PushInlineFrame`] wrote that exact
    /// block into this frame's EP from a compile-time constant, so both guards are unnecessary.
    /// An EP escape replaces that block with a Proc, so emit a NoEPEscape patch point first.
    fn push_invoke_block_iseq_direct(&mut self, block: BlockId, iseq: IseqPtr, block_iseq: IseqPtr, level: u32, args: Vec<InsnId>, state: InsnId) -> InsnId {
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoEPEscape(iseq), state });
        let ep = self.get_ep(block, level);
        let block_handler = self.load_ep_env_field(block, ep, EnvField::Specval, types::CInt64);
        let captured = self.untag_block_handler(block, block_handler);
        self.push_insn(block, Insn::InvokeBlockIseqDirect { iseq: block_iseq, captured, args, state })
    }

    /// Dispatch `yield` to the profiled ISEQ blocks. If `monomorphic_iseq`, it guards on a single ISEQ
    /// and side-exit if it doesn't match. Otherwise, it also generates an ifunc handler and a fallback.
    fn dispatch_invoke_block_iseqs(
        &mut self,
        iseqs: &[IseqPtr],
        monomorphic_iseq: bool,
        block: BlockId,
        insn_idx: u32,
        level: u32,
        cd: *const rb_call_data,
        flags: u32,
        args: Vec<InsnId>,
        state: InsnId,
    ) -> (BlockId, InsnId) {
        assert!(!iseqs.is_empty());
        let ep = self.get_ep(block, level);
        let block_handler = self.load_ep_env_field(block, ep, EnvField::Specval, types::CInt64);

        // The handler must be an ISEQ block: VM_BH_ISEQ_BLOCK_P is `& 0x3 == 0x1`.
        let tag_mask = self.push_insn(block, Insn::Const { val: Const::CInt64(0x3) });
        let tag = self.push_insn(block, Insn::IntAnd { left: block_handler, right: tag_mask });

        // Monomorphic: guard the tag and the ISEQ, then invoke directly in-place.
        // No need for new HIR blocks.
        if iseqs.len() == 1 && monomorphic_iseq && !self.policy.no_side_exits {
            let block_iseq = iseqs[0];
            self.push_insn(block, Insn::GuardBitEquals { val: tag, expected: Const::CInt64(0x1), reason: Box::new(SideExitReason::InvokeBlockHandlerNotIseq), state, recompile: Some(Recompile) });
            let captured = self.untag_block_handler(block, block_handler);

            // Guard captured->code.iseq is the profiled block iseq. The ISEQ is a GC object that
            // can be moved by compaction, so bake it in as a `Const::Value` rather than a raw
            // `Const::CPtr` to let the GC mark it and update the pointer embedded in JIT code.
            let captured_iseq = self.load_captured_code_iseq(block, captured);
            self.push_insn(block, Insn::GuardBitEquals { val: captured_iseq, expected: Const::Value(VALUE::from(block_iseq)), reason: Box::new(SideExitReason::InvokeBlockIseqChanged), state, recompile: Some(Recompile) });

            let result = self.push_insn(block, Insn::InvokeBlockIseqDirect { iseq: block_iseq, captured, args, state });
            return (block, result);
        }

        // Otherwise, compare the handler against each candidate and use the fallback if missed.
        let join_block = self.new_block(insn_idx);
        let join_param = self.push_insn(join_block, Insn::Param);
        let dispatch_block = self.new_block(insn_idx);
        let fallback_block = self.new_block(insn_idx);

        let iseq_tag = self.push_insn(block, Insn::Const { val: Const::CInt64(0x1) });
        let tag_matches = self.push_insn(block, Insn::IsBitEqual { left: tag, right: iseq_tag });
        self.push_insn(block, Insn::CondBranch {
            val: tag_matches,
            if_true: BranchEdge { target: dispatch_block, args: vec![] },
            if_false: BranchEdge { target: fallback_block, args: vec![] },
        });

        let captured = self.untag_block_handler(dispatch_block, block_handler);
        let captured_iseq = self.load_captured_code_iseq(dispatch_block, captured);

        let mut compare_block = dispatch_block;
        for &block_iseq in iseqs {
            // Use `Const::Value` so that the GC updates the ISEQ pointer on compaction. See above.
            let expected = self.push_insn(compare_block, Insn::Const { val: Const::Value(VALUE::from(block_iseq)) });
            let iseq_matches = self.push_insn(compare_block, Insn::IsBitEqual { left: captured_iseq, right: expected });
            let direct_block = self.new_block(insn_idx);
            let miss_block = self.new_block(insn_idx);
            self.push_insn(compare_block, Insn::CondBranch {
                val: iseq_matches,
                if_true: BranchEdge { target: direct_block, args: vec![] },
                if_false: BranchEdge { target: miss_block, args: vec![] },
            });
            let direct_result = self.push_insn(direct_block, Insn::InvokeBlockIseqDirect { iseq: block_iseq, captured, args: args.clone(), state });
            self.push_insn(direct_block, Insn::Jump(BranchEdge { target: join_block, args: vec![direct_result] }));
            compare_block = miss_block;
        }
        self.push_insn(compare_block, Insn::Jump(BranchEdge { target: fallback_block, args: vec![] }));

        let (fallback_block, fallback_result) = self.dispatch_invoke_block_fallback(
            fallback_block, insn_idx, level, Some((block_handler, tag)), cd, flags, args, state, InvokeBlockPolymorphicMiss,
        );
        self.push_insn(fallback_block, Insn::Jump(BranchEdge { target: join_block, args: vec![fallback_result] }));

        (join_block, join_param)
    }

    /// Dispatch IFUNC handler or generic fallback for `yield`, depending on the block handler tag.
    fn dispatch_invoke_block_fallback(
        &mut self,
        block: BlockId,
        insn_idx: u32,
        level: u32,
        loaded_block_handler: Option<(InsnId, InsnId)>,
        cd: *const rb_call_data,
        flags: u32,
        args: Vec<InsnId>,
        state: InsnId,
        reason: SendFallbackReason,
    ) -> (BlockId, InsnId) {
        if !can_direct_invoke_block(flags) {
            let result = self.push_insn(block, Insn::InvokeBlock { cd, args, state, reason });
            return (block, result);
        }

        // Load the block handler from the current frame's LEP.
        let (block_handler, tag_bits) = loaded_block_handler.unwrap_or_else(|| {
            let lep = self.get_ep(block, level);
            let block_handler = self.load_ep_env_field(block, lep, EnvField::Specval, types::CInt64);
            let tag_mask = self.push_insn(block, Insn::Const { val: Const::CInt64(0x3) });
            let tag_bits = self.push_insn(block, Insn::IntAnd { left: block_handler, right: tag_mask });
            (block_handler, tag_bits)
        });

        // Check the IFUNC tag: VM_BH_IFUNC_P is `& 0x3 == 0x3`
        let ifunc_tag = self.push_insn(block, Insn::Const { val: Const::CInt64(0x3) });
        let is_ifunc = self.push_insn(block, Insn::IsBitEqual { left: tag_bits, right: ifunc_tag });

        let join_block = self.new_block(insn_idx);
        let join_param = self.push_insn(join_block, Insn::Param);
        let ifunc_block = self.new_block(insn_idx);
        let generic_block = self.new_block(insn_idx);
        self.push_insn(block, Insn::CondBranch {
            val: is_ifunc,
            if_true: BranchEdge { target: ifunc_block, args: vec![] },
            if_false: BranchEdge { target: generic_block, args: vec![] },
        });

        let ifunc_result = self.push_insn(ifunc_block, Insn::InvokeBlockIfunc { cd, block_handler, args: args.clone(), state });
        self.push_insn(ifunc_block, Insn::Jump(BranchEdge { target: join_block, args: vec![ifunc_result] }));

        let generic_result = self.push_insn(generic_block, Insn::InvokeBlock { cd, args, state, reason });
        self.push_insn(generic_block, Insn::Jump(BranchEdge { target: join_block, args: vec![generic_result] }));

        (join_block, join_param)
    }

    // Add an instruction to an SSA block
    fn push_insn_id(&mut self, block: BlockId, insn_id: InsnId) -> InsnId {
        self.blocks[block].insns.push(insn_id);
        insn_id
    }

    /// Return the number of instructions
    pub fn num_insns(&self) -> usize {
        self.insns.len()
    }

    /// Return the deepest inlining nesting present in this function's frames.
    /// The top-level frame is depth 0, so a function that inlines nothing
    /// returns 0. Codegen uses this to size the per-function JITFrame slot
    /// region, which needs one slot per simultaneously live frame, i.e.
    /// `inlining_depth() + 1` slots. This is a measurement of what the function
    /// actually contains, not a configured limit.
    pub fn inlining_depth(&self) -> InlineDepth {
        self.insns.iter().filter_map(|insn| match insn {
            Insn::Snapshot { state } => Some(state.depth),
            _ => None,
        }).max().unwrap_or(0)
    }

    /// Return a resolved, freshly allocated FrameState at the given instruction index.
    pub fn frame_state(&self, insn_id: InsnId) -> FrameState {
        match self.find(insn_id) {
            Insn::Snapshot { state } => *state,
            insn => panic!("Unexpected non-Snapshot {insn} when looking up FrameState"),
        }
    }

    /// Return an unresolved FrameState reference at the given instruction index.
    pub fn frame_state_ref(&self, insn_id: InsnId) -> &FrameState {
        match self.find_ref(insn_id) {
            Insn::Snapshot { state } => state,
            insn => panic!("Unexpected non-Snapshot {insn} when looking up FrameState"),
        }
    }

    /// Return a FrameState's iseq at the given instruction index.
    pub fn frame_state_iseq(&self, insn_id: InsnId) -> *const rb_iseq_t {
        self.frame_state_ref(insn_id).iseq
    }

    /// Return a FrameState's interpreter instruction index.
    pub fn frame_state_insn_idx(&self, insn_id: InsnId) -> YarvInsnIdx {
        self.frame_state_ref(insn_id).insn_idx
    }

    /// Return the inlining depth recorded on the `Snapshot` at the given
    /// instruction index. This peeks the field directly so callers that only
    /// need the depth avoid cloning the whole `FrameState`, including its stack
    /// and locals, the way [`Function::frame_state`] does.
    fn frame_depth(&self, insn_id: InsnId) -> InlineDepth {
        let insn_id = self.union_find.borrow().find_const(insn_id);
        match &self.insns[insn_id] {
            Insn::Snapshot { state } => state.depth,
            insn => panic!("Unexpected non-Snapshot {insn} when looking up frame depth"),
        }
    }

    /// Return whether the representative of `insn_id` is a `SendDirect` without
    /// cloning the instruction or resolving its operands.
    fn is_send_direct(&self, insn_id: InsnId) -> bool {
        matches!(self.find_ref(insn_id), Insn::SendDirect(..))
    }

    fn is_invoke_block_iseq_direct(&self, insn_id: InsnId) -> bool {
        matches!(self.find_ref(insn_id), Insn::InvokeBlockIseqDirect { .. })
    }

    fn new_block(&mut self, insn_idx: u32) -> BlockId {
        let id = BlockId::from(self.blocks.len());
        let block = Block {
            insn_idx,
            .. Block::default()
        };
        self.blocks.push(block);
        id
    }

    fn remove_block(&mut self, block_id: BlockId) {
        if BlockId::from(self.blocks.len() - 1) != block_id {
            panic!("Can only remove the last block");
        }
        self.blocks.pop();
    }

    /// Return an iterator over the successor blocks of `block`. NB: the iteration order is
    /// intentionally undefined and the same BlockId may be yielded multiple times.
    fn successors(&self, block: BlockId) -> impl Iterator<Item = BlockId> + '_ {
        // Read the terminator directly rather than through `find`, which clones the whole `Insn`.
        // `find` also resolves the id through union-find, but a terminator is never unioned: it
        // produces no value, and `make_equal_to` asserts `has_output()`. So the instruction stored
        // at this id is always the terminator itself, and reading it by reference matches what
        // `find` would return.
        let terminator = &self.insns[*self.blocks[block].insns.last().unwrap()];

        let (first, second, rest): (Option<BlockId>, Option<BlockId>, &[BlockId]) = match terminator {
            Insn::CondBranch { if_true, if_false, .. } => (Some(if_true.target), Some(if_false.target), &[]),
            Insn::CondBranchHasType(insn) => (Some(insn.if_true.target), Some(insn.if_false.target), &[]),
            Insn::CondBranchTest { if_true, if_false, .. } => (Some(if_true.target), Some(if_false.target), &[]),
            Insn::Jump(edge) => (Some(edge.target), None, &[]),
            Insn::Entries { targets } => (None, None, targets.as_slice()),

            // Terminators such as `Return`, `SideExit`, `Throw`, and
            // `Unreachable` have no successors. A block that does not end in a
            // terminator is malformed, but we still want to traverse a poorly
            // constructed CFG when debugging, so we treat it as having no
            // successors; the validation routines report the missing
            // terminator separately.
            _ => (None, None, &[]),
        };

        first.into_iter().chain(second).chain(rest.iter().copied())
    }

    /// Return a reference to the Block at the given index.
    pub fn block(&self, block_id: BlockId) -> &Block {
        &self.blocks[block_id]
    }

    /// Return a reference to the entry block.
    pub fn entry_block(&self) -> &Block {
        &self.blocks[self.entry_block]
    }

    /// Return the number of blocks
    pub fn num_blocks(&self) -> usize {
        self.blocks.len()
    }

    pub fn assume_single_ractor_mode(&mut self, block: BlockId, state: InsnId) -> bool {
        if unsafe { rb_jit_multi_ractor_p() } {
            false
        } else {
            self.push_insn(block, Insn::PatchPoint { invariant: Invariant::SingleRactorMode, state });
            true
        }
    }

    /// Assume that only the root box is active, so we can safely read from the prime classext.
    /// Returns true if safe to assume so and emits a PatchPoint.
    pub fn assume_root_box(&mut self, block: BlockId, state: InsnId) -> bool {
        if invariants::non_root_box_created() {
            false
        } else {
            self.push_insn(block, Insn::PatchPoint { invariant: Invariant::RootBoxOnly, state });
            true
        }
    }

    /// Assume that objects of a given class will have no singleton class.
    /// Returns true if safe to assume so and emits a PatchPoint.
    /// Returns false if we've already seen a singleton class for this class,
    /// to avoid an invalidation loop.
    pub fn assume_no_singleton_classes(&mut self, block: BlockId, klass: VALUE, state: InsnId) -> bool {
        if !klass.instance_can_have_singleton_class() {
            // This class can never have a singleton class, so no patchpoint needed.
            return true;
        }
        if klass.is_singleton_class() {
            // When a value has a singleton class, its effective class can't change anymore.
            // No patchpoint needed.
            return true;
        }
        if self.was_invalidated_for_singleton_class_creation && invariants::has_singleton_class_of(klass) {
            // A previous compilation of this ISEQ was invalidated for singleton class
            // creation. Avoid repeating the invalidation.
            return false;
        }
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoSingletonClass { klass }, state });
        true
    }

    pub fn assume_bop_not_redefined(&mut self, block: BlockId, klass: RedefinitionFlag, bop: ruby_basic_operators, state: InsnId) -> bool {
        if !unsafe { rb_BASIC_OP_UNREDEFINED_P(bop, klass) } {
            return false;
        }
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::BOPRedefined { klass, bop }, state });
        true
    }

    pub fn guard_bop_not_redefined(&mut self, block: BlockId, klass: RedefinitionFlag, bop: ruby_basic_operators, state: InsnId) -> bool {
        if self.assume_bop_not_redefined(block, klass, bop, state) {
            return true;
        }
        self.push_insn(block, Insn::SideExit { state, reason: Box::new(SideExitReason::PatchPoint(Invariant::BOPRedefined { klass, bop })), recompile: None });
        false
    }

    pub fn count(&mut self, block: BlockId, counter: Counter) {
        if get_option!(stats) {
            self.push_insn(block, Insn::IncrCounter(counter));
        }
    }

    fn count_send(&mut self, block: BlockId, send: InsnId, counter: Counter) {
        debug_assert!(self.insns[send].is_send());
        if get_option!(stats) {
            let counter = self.push_insn(block, Insn::IncrCounter(counter));
            self.send_counters.insert(counter, send);
        }
    }

    /// Do a shallow look up of the instruction ID in the union-find. Does inspect or rewrite any
    /// operands.
    pub fn find_id(&self, insn_id: InsnId) -> InsnId {
        self.union_find.borrow().find_const(insn_id)
    }

    /// Return a copy of the instruction where the instruction and its operands have been read from
    /// the union-find table (to find the current most-optimized version of this instruction). See
    /// [`UnionFind`] for more.
    ///
    /// This is _the_ function for reading [`Insn`]. Use frequently. Example:
    ///
    /// ```ignore
    /// match func.find(insn_id) {
    ///   IfTrue { val, target } if func.is_truthy(val) => {
    ///     let jump = self.new_insn(Insn::Jump(target));
    ///     func.make_equal_to(insn_id, jump);
    ///   }
    ///   _ => {}
    /// }
    /// ```
    ///
    /// You should prefer [`Function::resolve`] and [`ResolvedInsnId::insn`] when you want to read an
    /// instruction without cloning it.
    pub fn find(&self, insn_id: InsnId) -> Insn {
        macro_rules! find {
            ( $x:expr ) => {
                {
                    // TODO(max): Figure out why borrow_mut().find() causes `already borrowed:
                    // BorrowMutError`
                    self.union_find.borrow().find_const($x)
                }
            };
        }
        let insn_id = find!(insn_id);
        let mut result = self.insns[insn_id].clone();
        result.for_each_operand_mut(&mut |operand: &mut InsnId| {
            *operand = find!(*operand);
        });
        result
    }

    /// Return a reference to the instruction at `insn_id` (after resolving via union-find)
    /// without cloning it. Unlike [`ResolvedInsnId::insn`], this does not require the operands
    /// to have been resolved first, so the returned instruction's operands may be stale. Use it
    /// when the caller only inspects the opcode, or resolves the operands itself.
    pub fn find_ref(&self, insn_id: InsnId) -> &Insn {
        &self.insns[self.find_id(insn_id)]
    }

    /// Make the operands of the instruction at `find(insn_id)` point to the current representative
    /// of each operand.
    ///
    /// Meant to be used in tandem with [`ResolvedInsnId::insn`]. Example:
    ///
    /// ```ignore
    /// match func.resolve(insn_id).insn(func) {
    ///   ...
    /// }
    /// ```
    pub fn resolve(&mut self, insn_id: InsnId) -> ResolvedInsnId {
        let union_find = self.union_find.borrow();
        let insn_id = union_find.find_const(insn_id);
        self.insns[insn_id].for_each_operand_mut(&mut |operand: &mut InsnId| {
            *operand = union_find.find_const(*operand);
        });
        ResolvedInsnId(insn_id)
    }

    /// Update DynamicSendReason for the instruction at insn_id
    fn set_dynamic_send_reason(&mut self, insn_id: InsnId, dynamic_send_reason: SendFallbackReason) {
        use Insn::*;
        // Always set the reason: convert_no_profile_sends depends on it to identify
        // sends that should be converted to side exits for exit-based recompilation.
        match &mut self.insns[insn_id] {
            Send { reason, .. }
            | SendForward { reason, .. }
            | InvokeSuper { reason, .. }
            | InvokeSuperForward { reason, .. }
            | InvokeBlock { reason, .. }
            => {
                // Ignore the case where the instruction is intentionally a fallback for a
                // polymorphic send. We already know that case is a lost cause.
                if *reason != SendFallbackReason::SendPolymorphicFallback {
                    *reason = dynamic_send_reason;
                }
            }
            _ => unreachable!("unexpected instruction {} at {insn_id}", self.find(insn_id))
        }
    }

    /// Replace `insn` with the new instruction `replacement`, which will get appended to `insns`.
    fn make_equal_to(&mut self, insn: InsnId, replacement: InsnId) {
        assert!(self.insns[insn].has_output(),
                "Don't use make_equal_to for instruction with no output");
        assert!(self.insns[replacement].has_output(),
                "Can't replace instruction that has output with instruction that has no output");
        // Don't push it to the block
        self.union_find.borrow_mut().make_equal_to(insn, replacement);
    }

    pub fn type_of(&self, insn: InsnId) -> Type {
        assert!(self.insns[insn].has_output());
        self.insn_types[self.union_find.borrow_mut().find(insn)]
    }

    /// Check if the type of `insn` is a subtype of `ty`.
    pub fn is_a(&self, insn: InsnId, ty: Type) -> bool {
        self.type_of(insn).is_subtype(ty)
    }

    fn infer_type(&self, insn: InsnId) -> Type {
        assert!(self.insns[insn].has_output());
        match &self.insns[insn] {
            Insn::Param => unimplemented!("params should not be present in block.insns"),
            Insn::LoadArg { val_type, .. } => *val_type,
            Insn::SetGlobal { .. } | Insn::Jump(_) | Insn::Entries { .. } | Insn::EntryPoint { .. }
            | Insn::Comment { .. }
            | Insn::CondBranch { .. } | Insn::CondBranchHasType { .. } | Insn::CondBranchTest { .. }
            | Insn::Return { .. } | Insn::Throw { .. }
            | Insn::PatchPoint { .. } | Insn::SetIvar { .. } | Insn::SetClassVar { .. } | Insn::ArrayExtend { .. }
            | Insn::ArrayPush { .. } | Insn::SideExit { .. } | Insn::SetLocal { .. }
            | Insn::IncrCounter(_) | Insn::IncrCounterPtr { .. }
            | Insn::CheckInterrupts { .. } | Insn::BreakPoint | Insn::Unreachable
            | Insn::StoreField { .. } | Insn::WriteBarrier { .. } | Insn::HashAset { .. } | Insn::ArrayStore { .. }
            | Insn::F64GuardNonnegative { .. }
            | Insn::PushInlineFrame { .. } | Insn::PopInlineFrame { .. } =>
                panic!("Cannot infer type of instruction with no output: {}. See Insn::has_output().", self.insns[insn]),
            Insn::Const { val: Const::Value(val) } => Type::from_value(*val),
            Insn::Const { val: Const::CBool(val) } => Type::from_cbool(*val),
            Insn::Const { val: Const::CInt8(val) } => Type::from_cint(types::CInt8, *val as i64),
            Insn::Const { val: Const::CInt16(val) } => Type::from_cint(types::CInt16, *val as i64),
            Insn::Const { val: Const::CInt32(val) } => Type::from_cint(types::CInt32, *val as i64),
            Insn::Const { val: Const::CInt64(val) } => Type::from_cint(types::CInt64, *val),
            Insn::Const { val: Const::CUInt8(val) } => Type::from_cint(types::CUInt8, *val as i64),
            Insn::Const { val: Const::CUInt16(val) } => Type::from_cint(types::CUInt16, *val as i64),
            Insn::Const { val: Const::CUInt32(val) } => Type::from_cint(types::CUInt32, *val as i64),
            Insn::Const { val: Const::CAttrIndex(val) } => Type::from_cint(types::CAttrIndex, *val as i64),
            Insn::Const { val: Const::CShape(val) } => Type::from_cint(types::CShape, val.0 as i64),
            Insn::Const { val: Const::CUInt64(val) } => Type::from_cint(types::CUInt64, *val as i64),
            Insn::Const { val: Const::CPtr(val) } => Type::from_cptr(*val),
            Insn::Const { val: Const::CDouble(val) } => Type::from_double(*val),
            Insn::Test { val } if self.type_of(*val).is_known_falsy() => Type::from_cbool(false),
            Insn::Test { val } if self.type_of(*val).is_known_truthy() => Type::from_cbool(true),
            Insn::Test { .. } => types::CBool,
            Insn::IsMethodCfunc { .. } => types::CBool,
            Insn::IsBitEqual { .. } => types::CBool,
            Insn::IsBitNotEqual { .. } => types::CBool,
            Insn::BoxBool { .. } => types::BoolExact,
            Insn::BoolNegate { val } if self.type_of(*val).is_known_falsy() => types::TrueClass,
            Insn::BoolNegate { val } if self.type_of(*val).is_known_truthy() => types::FalseClass,
            Insn::BoolNegate { .. } => types::BoolExact,
            Insn::BoxFixnum { .. } => types::Fixnum,
            Insn::UnboxFixnum { val } => self
                .type_of(*val)
                .fixnum_value()
                .map_or(types::CInt64, |fixnum| Type::from_cint(types::CInt64, fixnum)),
            Insn::FixnumAref { .. } => types::Fixnum,
            Insn::StringCopy { .. } => types::StringExact,
            Insn::StringIntern { .. } => types::Symbol,
            Insn::StringConcat { .. } => types::StringExact,
            Insn::StringCoderange { .. } => types::CInt64,
            Insn::StringGetbyte { .. } => types::Fixnum,
            Insn::StringByteslice { .. } => types::StringExact.union(types::NilClass),
            Insn::StringSetbyteFixnum { .. } => types::Fixnum,
            Insn::StringAppend { .. } => types::StringExact,
            Insn::StringAppendCodepoint { .. } => types::StringExact,
            Insn::StringEqual { .. } => types::BoolExact,
            Insn::LoadFixnum { .. } => types::Fixnum,
            Insn::ToRegexp { .. } => types::RegexpExact,
            Insn::NewArray { .. } => types::ArrayExact,
            Insn::ArrayDup { .. } => types::ArrayExact,
            Insn::ArrayAref { .. } => types::BasicObject,
            Insn::ArrayArefChecked { .. } => types::BasicObject,
            Insn::ArrayPop { .. } => types::BasicObject,
            Insn::ArrayLength { .. } => types::CInt64,
            Insn::AdjustBounds { .. } => types::CInt64,
            Insn::HashAref { .. } => types::BasicObject,
            Insn::NewHash { .. } => types::HashExact,
            Insn::HashDup { .. } => types::HashExact,
            Insn::NewRange { .. } => types::RangeExact,
            Insn::NewRangeFixnum { .. } => types::RangeExact,
            Insn::ObjectAlloc { .. } => types::HeapBasicObject,
            Insn::ObjectAllocClass { class, .. } => Type::from_class(*class),
            Insn::CCallWithFrame(insn) => insn.return_type,
            Insn::CCall { return_type, .. } => *return_type,
            Insn::CCallVariadic(insn) => insn.return_type,
            Insn::CheckMatch { .. } => types::BasicObject,
            Insn::GuardType { val, guard_type, .. } => self.type_of(*val).intersection(*guard_type),
            Insn::RefineType { val, new_type, .. } => self.type_of(*val).intersection(*new_type),
            Insn::GuardBitEquals { val, expected, .. } => self.type_of(*val).intersection(Type::from_const(*expected)),
            Insn::GuardAnyBitSet { val, .. } => self.type_of(*val),
            Insn::GuardNoBitsSet { val, .. } => self.type_of(*val),
            Insn::GuardNotNull { val, .. } => self.type_of(*val),
            Insn::GuardLess { left, .. } => self.type_of(*left),
            Insn::GuardGreaterEq { left, .. } => self.type_of(*left),
            Insn::FixnumAdd  { .. } => types::Fixnum,
            Insn::FixnumSub  { .. } => types::Fixnum,
            Insn::FixnumMult { .. } => types::Fixnum,
            Insn::FixnumDiv { left, right, .. } => {
                let left = self.type_of(*left).fixnum_value();
                let right = self.type_of(*right).fixnum_value();

                // FIXNUM_MIN / -1 overflows to a Bignum, but no other combination does. If we know
                // that either operand does not match that case, we can safely assume Fixnum.
                if left.is_some_and(|left| left != RUBY_FIXNUM_MIN as i64)
                    || right.is_some_and(|right| right != -1)
                {
                    types::Fixnum
                } else {
                    types::Integer
                }
            }
            Insn::FixnumMod  { .. } => types::Fixnum,
            Insn::UnboxFloat { .. }
            | Insn::UnboxRubyFloat { .. }
            | Insn::FixnumToF64 { .. }
            | Insn::F64BinOp { .. }
            | Insn::F64UnaryOp { .. }
            | Insn::F64Sin { .. }
            | Insn::F64Cos { .. }
            | Insn::F64Pow { .. } => types::CDouble,
            Insn::BoxFloat { val, .. } => self
                .type_of(*val)
                .cdouble_value()
                .and_then(VALUE::flonum_from_f64)
                .map_or(types::Float, Type::from_value),
            Insn::F64BoolCmp { .. }
            | Insn::F64FixnumBoolCmp { .. } => types::BoolExact,
            Insn::F64ToFixnum { .. } => types::Fixnum,
            Insn::FixnumEq   { .. } => types::BoolExact,
            Insn::FixnumLt   { .. } => types::BoolExact,
            Insn::FixnumLe   { .. } => types::BoolExact,
            Insn::FixnumGt   { .. } => types::BoolExact,
            Insn::FixnumGe   { .. } => types::BoolExact,
            Insn::FixnumAnd  { .. } => types::Fixnum,
            Insn::FixnumOr   { .. } => types::Fixnum,
            Insn::FixnumXor  { .. } => types::Fixnum,
            Insn::IntAdd { .. } => types::CInt64,
            Insn::IntLt { .. } => types::CBool,
            Insn::IntAnd { .. } => types::CInt64,
            Insn::IntOr { left, .. } => self.type_of(*left).unspecialized(),
            Insn::FixnumLShift { .. } => types::Fixnum,
            Insn::FixnumRShift { .. } => types::Fixnum,
            Insn::PutSpecialObject { .. } => types::BasicObject,
            Insn::SendDirect(_) => types::BasicObject,
            Insn::Send { .. } => types::BasicObject,
            Insn::SendForward { .. } => types::BasicObject,
            Insn::InvokeSuper { .. } => types::BasicObject,
            Insn::InvokeSuperForward { .. } => types::BasicObject,
            Insn::InvokeBlock { .. } => types::BasicObject,
            Insn::InvokeBlockIfunc { .. } => types::BasicObject,
            Insn::InvokeProc { .. } => types::BasicObject,
            Insn::InvokeBlockIseqDirect { .. } => types::BasicObject,
            Insn::InvokeBuiltin { return_type, .. } => *return_type,
            Insn::Defined { pushval, .. } => Type::from_value(*pushval).union(types::NilClass),
            Insn::DefinedIvar { pushval, .. } => Type::from_value(*pushval).union(types::NilClass),
            Insn::GetConstant { .. } => types::BasicObject,
            Insn::GetConstantPath { .. } => types::BasicObject,
            Insn::IsBlockGiven { .. } => types::BoolExact,
            Insn::FixnumBitCheck { val, index } => match self.type_of(*val).fixnum_value() {
                // Known kw_bits, e.g. from an inlined call site with keyword arguments. Like
                // checkkeyword, true iff bit `index` is clear.
                Some(bits) => Type::from_value(if (bits >> index) & 1 == 0 { Qtrue } else { Qfalse }),
                None => types::BoolExact,
            },
            Insn::ArrayMax { .. } => types::BasicObject,
            Insn::ArrayMin { .. } => types::BasicObject,
            Insn::ArrayInclude { .. } => types::BoolExact,
            Insn::ArrayPackBuffer { .. } => types::String,
            Insn::DupArrayInclude { .. } => types::BoolExact,
            Insn::ArrayHash { .. } => types::Fixnum,
            Insn::GetGlobal { .. } => types::BasicObject,
            Insn::GetIvar { .. } => types::BasicObject,
            Insn::LoadPC => types::CPtr,
            Insn::LoadSP => types::CPtr,
            Insn::LoadEC => types::CPtr,
            Insn::GetEP { .. } => types::CPtr,
            Insn::LoadSelf => if self.self_is_heap_object { types::HeapBasicObject } else { types::BasicObject },
            &Insn::LoadField { return_type, .. } => return_type,
            Insn::GetSpecialSymbol { .. } => types::StringExact.union(types::NilClass),
            Insn::GetSpecialNumber { .. } => types::StringExact.union(types::NilClass),
            Insn::GetClassVar { .. } => types::BasicObject,
            Insn::ToNewArray { .. } => types::ArrayExact,
            Insn::ToArray { .. } => types::ArrayExact,
            Insn::AnyToString { .. } => types::StringExact,
            Insn::FixnumToString { .. } => types::StringExact,
            Insn::IsBlockParamModified { .. } => types::CBool,
            Insn::GetBlockParam { .. } => types::BasicObject,
            Insn::SymToProc { .. } => types::BasicObject,
            // The type of Snapshot doesn't really matter; it's never materialized. It's used only
            // as a reference for FrameState, which we use to generate side-exit code.
            Insn::Snapshot { .. } => types::Any,
            Insn::IsA { .. } => types::BoolExact,
        }
    }

    /// Set self.param_types. They are copied to the param types of jit_entry_blocks.
    fn set_param_types(&mut self) {
        let iseq = self.iseq;
        let params = unsafe { iseq.params() };
        let param_size = params.size.to_usize();
        let rest_param_idx = iseq_rest_param_idx(&params);

        self.param_types.push(types::BasicObject); // self
        for local_idx in 0..param_size {
            let param_type = if Some(local_idx as i32) == rest_param_idx {
                types::ArrayExact // Rest parameters are always ArrayExact
            } else {
                types::BasicObject
            };
            self.param_types.push(param_type);
        }
    }

    /// Copy self.param_types to the param types of jit_entry_blocks.
    fn copy_param_types(&mut self) {
        for jit_entry_block in self.jit_entry_blocks.iter() {
            let entry_params = self.blocks[*jit_entry_block].params.iter();
            let param_types = self.param_types.iter();
            assert!(
                param_types.len() >= entry_params.len(),
                "param types should be initialized before type inference",
            );
            for (param, param_type) in std::iter::zip(entry_params, param_types) {
                // We know that function parameters are BasicObject or some subclass
                self.insn_types[*param] = *param_type;
            }
        }
    }

    fn infer_types(&mut self) {
        // Reset all types
        self.insn_types.fill(types::Empty);

        // Fill entry parameter types
        self.copy_param_types();

        let rpo = self.reverse_post_order();
        self.num_instructions = self.infer_types_in_rpo(self.entries_block, &rpo).0;
    }

    /// Infer types for instructions from `entry` until `stop`, returning reachable blocks in RPO.
    fn infer_types_until(&mut self, entry: BlockId, stop: BlockId) -> Vec<BlockId> {
        let rpo = self.reverse_post_order_from(entry, Some(stop));
        for &block in &rpo {
            for &id in self.blocks[block].params.iter().chain(&self.blocks[block].insns) {
                self.insn_types[id] = types::Empty;
            }
        }
        let (_, reachable) = self.infer_types_in_rpo(entry, &rpo);
        rpo.into_iter().filter(|&b| reachable.get(b)).collect()
    }

    /// Infer types for instructions in `rpo`, starting reachability from `entry`.
    fn infer_types_in_rpo(&mut self, entry: BlockId, rpo: &[BlockId]) -> (usize, BlockSet) {
        // Assign `new_type` to `insn` if it differs from the recorded type.
        // Returns `true` if a write actually happened, `false` if the type
        // Macro instead of closure so the borrow checker sees individual field
        // accesses rather than an `&mut self` borrow that conflicts with
        // `&self.insns` held by an outer match.
        macro_rules! set_type {
            ($insn:expr, $new_type:expr) => {{
                let insn = $insn;
                let new_type = $new_type;
                let old_type = self.insn_types[self.union_find.borrow_mut().find(insn)];
                if old_type.bit_equal(new_type) {
                    false
                } else {
                    self.insn_types[insn] = new_type;
                    true
                }
            }};
        }

        let mut reachable = BlockSet::with_capacity(self.blocks.len());
        reachable.insert(entry);

        // Repeatedly walk the graph in RPO order, computing types until fixpoint. For each
        // iteration over the CFG, track the following two attributes to detect the fixpoint:
        //
        // 1. if new types were inferred
        // 2. if back edges were traversed
        //
        // For point (1), if no new types were inferred it means no new information is available.
        // Further repetitions will not change the result.
        //
        // For point (2), if the RPO walk does not traverse a back edge, type information can only
        // be propagated forwards. It follows that a node's type can only be inferred from its
        // predecessors. RPO ordering ensures all of a node's predecessors have been processed;
        // therefore, a single walk of the RPO ordering will reach the fixpoint.
        // Map BlockId -> rpo index. Used to detect back edge traversal. If an edge targets a block
        // with rpo index <= the current rpo index it's a back edge. Note that `rpo_order` must be
        // of size `self.blocks.len()` to support all possible block IDs; however, `rpo` only
        // includes reachable blocks. Any blocks not present in `rpo` default to `usize::MAX`.
        let mut rpo_order = vec![usize::MAX; self.blocks.len()];
        for (idx, &block_id) in rpo.iter().enumerate() {
            rpo_order[block_id] = idx;
        }
        loop {
            let mut changed = false;
            let mut traversed_back_edge = false;
            let mut num_instructions = 0;
            for (rpo_index, &block) in rpo.iter().enumerate() {
                if !reachable.get(block) { continue; }
                for i in 0..self.blocks[block].insns.len() {
                    let insn_id = self.blocks[block].insns[i];
                    if self.insns[insn_id].counts_against_inlining_budget() {
                        num_instructions += 1;
                    }
                    // Mark an edge reachable and flow the edge's arg types into the target's params.
                    macro_rules! mark_reachable {
                        ($edge:expr) => {{
                            let edge = $edge;
                            reachable.insert(edge.target);
                            // Snapshot arg types before any param updates so phi-style
                            // updates happen in parallel (the args of a self-loop may name
                            // params of `target` itself).
                            let arg_types: Vec<Type> = edge.args.iter().map(|a| self.type_of(*a)).collect();
                            for (idx, arg_type) in arg_types.into_iter().enumerate() {
                                let param = self.blocks[edge.target].params[idx];
                                changed |= set_type!(param, self.type_of(param).union(arg_type));
                            }
                            traversed_back_edge |= rpo_order[edge.target] <= rpo_index;
                        }};
                    }
                    // Instructions without output, including branch instructions, can't be targets
                    // of make_equal_to, so we don't need find() here.
                    let insn_type = match &self.insns[insn_id] {
                        Insn::CondBranch { val, if_true, if_false } => {
                            assert!(!self.type_of(*val).bit_equal(types::Empty));
                            if self.type_of(*val).could_be(Type::from_cbool(true)) {
                                mark_reachable!(if_true);
                            }
                            if self.type_of(*val).could_be(Type::from_cbool(false)) {
                                mark_reachable!(if_false);
                            }
                            continue;
                        }
                        Insn::CondBranchHasType(insn) => {
                            let CondBranchHasTypeData { val, expected, if_true, if_false } = &**insn;
                            let val_type = self.type_of(*val);
                            // If we're looking at
                            //   CondBranchHasType v, T, if_true, if_false
                            // then we have four cases:
                            //
                            // * if v could be a T, then if_true is reachable
                            //   * if v is a T, then if_false is not reachable
                            //   * if v is not a T, then we don't know anything about if_false and
                            //     have to assume it's reachable
                            // * if v could not be a T, then if_true is not reachable
                            //   * if v is a T, then v has the Empty type which means neither is reachable
                            //   * if v is not a T, then it has some other non-Empty type that
                            //     overlaps with T and therefore if_false is reachable
                            //
                            // If you explode this decision tree out, you end up with the collapsed
                            // tree of two sequential not-mutually-exclusive checks:
                            //
                            // * if v could be a T, then if_true is reachable
                            // * (not else!) if v is not a T, then if_false is reachable
                            if val_type.could_be(*expected) {
                                mark_reachable!(if_true);
                            }
                            if !val_type.is_subtype(*expected) {
                                mark_reachable!(if_false);
                            }
                            continue;
                        }
                        Insn::CondBranchTest { val, if_true, if_false } => {
                            let val_type = self.type_of(*val);
                            if val_type.could_be(types::Truthy) {
                                mark_reachable!(if_true);
                            }
                            if val_type.could_be(types::Falsy) {
                                mark_reachable!(if_false);
                            }
                            continue;
                        }
                        &Insn::Jump(BranchEdge { target, ref args }) => {
                            if rpo_order[target] == usize::MAX {
                                continue;
                            }
                            reachable.insert(target);
                            let arg_types: Vec<Type> = args.iter().map(|a| self.type_of(*a)).collect();
                            for (idx, arg_type) in arg_types.into_iter().enumerate() {
                                let param = self.blocks[target].params[idx];
                                changed |= set_type!(param, self.type_of(param).union(arg_type));
                            }
                            traversed_back_edge |= rpo_order[target] <= rpo_index;
                            continue;
                        }
                        Insn::Entries { targets } => {
                            for &target in targets {
                                reachable.insert(target);
                            }
                            continue;
                        }
                        insn if insn.has_output() => self.infer_type(insn_id),
                        _ => continue,
                    };
                    changed |= set_type!(insn_id, insn_type);
                }
            }
            if !changed || !traversed_back_edge {
                return (num_instructions, reachable);
            }
        }
    }

    /// Extract the original value out of guards and RefineType instructions. Because it drops
    /// the most recent type information, this should be used only for checking pointer eqality.
    fn chase_insn(&self, insn: InsnId) -> InsnId {
        let id = self.union_find.borrow().find_const(insn);
        match self.insns[id] {
            Insn::GuardType { val, .. }
            | Insn::GuardBitEquals { val, .. }
            | Insn::GuardAnyBitSet { val, .. }
            | Insn::GuardNoBitsSet { val, .. }
            | Insn::GuardNotNull { val, .. } => self.chase_insn(val),
            | Insn::RefineType { val, .. } => self.chase_insn(val),
            _ => id,
        }
    }

    /// Whether `foo(&block)` can forward the block handler specval of `iseq`'s method frame to `cme`.
    /// A callee with `&nil` raises on a block, and one that doesn't use a block may warn.
    fn can_forward_block_specval(cme: *const rb_callable_method_entry_t, iseq: IseqPtr) -> bool {
        let callee_params = unsafe { get_def_iseq_ptr((*cme).def).params() };
        let local_params = unsafe { rb_get_iseq_body_local_iseq(iseq).params() };
        !callee_params.flags.accepts_no_block() && callee_params.flags.use_block() && local_params.flags.has_block()
    }

    /// Whether `block_arg` was profiled as `rb_block_param_proxy` (and optionally `nil`).
    fn is_resolvable_block_param_proxy(&self, block_arg: InsnId, state: InsnId) -> bool {
        let Some(profiles) = self.profiles.as_ref() else {
            return false;
        };
        let summary = self.profile_summary(profiles, block_arg, state);
        if summary.is_megamorphic() || summary.is_skewed_megamorphic() {
            return false;
        }
        let proxy_class = unsafe { rb_block_param_proxy }.class_of();
        summary.buckets().iter()
            .try_fold(false, |saw_proxy, profiled_type| {
                if profiled_type.class() == proxy_class {
                    Some(true)
                } else if profiled_type.is_nil() {
                    Some(saw_proxy)
                } else {
                    None
                }
            })
            .unwrap_or(false)
    }

    /// Compute the specval that `foo(&block_arg)` passes like vm_caller_setup_arg_block(): the
    /// method frame's specval for the proxy, or none for nil, even if the frame has a block.
    fn emit_block_specval(&mut self, block: BlockId, block_arg: InsnId, state: InsnId) -> (BlockId, InsnId) {
        let insn_idx = u32::try_from(self.frame_state_insn_idx(state)).unwrap();
        let proxy_block = self.new_block(insn_idx);
        let nil_block = self.new_block(insn_idx);
        let join_block = self.new_block(insn_idx);
        let proxy = self.push_insn(block, Insn::Const { val: Const::Value(unsafe { rb_block_param_proxy }) });
        let is_proxy = self.push_insn(block, Insn::IsBitEqual { left: block_arg, right: proxy });
        self.push_insn(block, Insn::CondBranch {
            val: is_proxy,
            if_true: BranchEdge { target: proxy_block, args: vec![] },
            if_false: BranchEdge { target: nil_block, args: vec![] },
        });

        // Forward the method frame's specval when `block_arg` is rb_block_param_proxy.
        let lep = self.get_ep(proxy_block, get_lvar_level(self.frame_state_iseq(state)));
        let specval = self.load_ep_env_field(proxy_block, lep, EnvField::Specval, types::CInt64);
        self.push_insn(proxy_block, Insn::Jump(BranchEdge { target: join_block, args: vec![specval] }));

        // Otherwise, pass no block for nil and side-exit on other block args (Proc, Symbol, etc.).
        self.push_insn(nil_block, Insn::GuardBitEquals {
            val: block_arg,
            expected: Const::Value(Qnil),
            reason: Box::new(SideExitReason::UnhandledBlockArg),
            state,
            recompile: Some(Recompile),
        });
        let no_block = self.push_insn(nil_block, Insn::Const { val: Const::CInt64(VM_BLOCK_HANDLER_NONE.into()) });
        self.push_insn(nil_block, Insn::Jump(BranchEdge { target: join_block, args: vec![no_block] }));

        let block_handler = self.push_insn(join_block, Insn::Param);
        self.insn_types[block_handler] = types::CInt64;
        (join_block, block_handler)
    }

    /// Return the profiled type of the HIR instruction at the given Snapshot, if it is known to be
    /// monomorphic or skewed polymorphic. This historical type
    /// record is not a guarantee and must be checked with a GuardType or similar.
    fn profiled_type_of_at(&self, insn: InsnId, state: InsnId) -> Option<ProfiledType> {
        match self.resolve_receiver_type_from_profile(insn, state) {
            ReceiverTypeResolution::Monomorphic { profiled_type }
            | ReceiverTypeResolution::SkewedPolymorphic { profiled_type } => Some(profiled_type),
            _ => None,
        }
    }

    /// Validate and normalize SendDirect arguments without emitting HIR.
    fn build_send_direct_args(&self, caller_args: &CallerArguments, caller_splat: Option<CallerSplat>, iseq: IseqPtr, has_block: bool) -> Result<SendDirectCall, SendDirectFailure> {
        can_direct_send(iseq, caller_args, has_block, caller_splat)?;
        // A forwardable callee takes the caller's arguments as is.
        if unsafe { iseq.params() }.flags.forwardable() {
            return Ok(SendDirectCall {
                args: caller_args.original.iter().copied().map(SendDirectArg::Existing).collect(),
                jit_entry_idx: 0,
            });
        }
        let args = Self::expand_caller_splat_args(caller_args, caller_splat);
        let (args, kw_bits) = Self::plan_send_direct_keyword_arguments(args, caller_args, iseq)
            .map_err(SendDirectFailure::new)?;
        let (mut args, jit_entry_idx) = Self::plan_send_direct_rest_parameter(args, iseq)
            .map_err(SendDirectFailure::new)?;
        // The hidden kw_bits local sits right after the keyword locals, so pass it
        // as an ordinary argument. The callee's JIT entry takes it like any other
        // parameter, and the arguments map 1:1 onto the callee's parameter locals.
        if callee_kw_bits_local_idx(iseq).is_some() {
            args.push(SendDirectArg::Constant(VALUE::fixnum_from_usize(kw_bits.to_usize())));
        }

        Ok(SendDirectCall {
            args,
            jit_entry_idx,
        })
    }

    /// Materialize a validated SendDirect call in the selected runtime path.
    ///
    /// `send_frame_state` is the frame state the SendDirect uses, which strips a profiled-nil or Proc block arg from the stack.
    /// `exit_state` is the pre-send frame state (block arg still on the stack). Any guard that side-exits before the call
    /// re-executes the `send` in the interpreter, so it must reconstruct the stack with the block arg present.
    ///
    /// A PatchPoint hoisted to just before a PushInlineFrame exits with this `exit_state` after the argument preparation
    /// emitted here has run. The interpreter then prepares the arguments again as part of the `send`, so the preparation
    /// must not have observable Ruby side effects (e.g., calling `to_proc`).
    fn emit_send_direct_args(&mut self, block: BlockId, call: SendDirectCall, original_args: &[InsnId], send_frame_state: InsnId, exit_state: InsnId) -> SendDirectArgs {
        let first_insn = self.blocks[block].insns.len();
        let args: Vec<_> = call
            .args
            .into_iter()
            .map(|arg| self.emit_send_direct_arg(block, arg, exit_state))
            .collect();

        assert!(self.blocks[block].insns[first_insn..].iter().all(|&insn_id| matches!(
            self.find_ref(insn_id),
            Insn::Const { .. } | Insn::ArrayAref { .. } | Insn::NewHash { .. } | Insn::NewArray { .. }
        )), "argument preparation must be safe to run twice");

        // If args were reordered or synthesized, create a new snapshot with the updated stack.
        let send_state = if args != original_args {
            let new_state = self.frame_state(send_frame_state).with_replaced_args(&args, original_args.len());
            self.push_insn(block, Insn::Snapshot { state: Box::new(new_state) })
        } else {
            send_frame_state
        };

        SendDirectArgs {
            state: send_state,
            args,
            jit_entry_idx: call.jit_entry_idx,
        }
    }

    fn emit_send_direct_arg(&mut self, block: BlockId, arg: SendDirectArg, state: InsnId) -> InsnId {
        match arg {
            SendDirectArg::Existing(value) => value,
            SendDirectArg::SplatElement { array, index } => {
                let index = self.push_insn(block, Insn::Const { val: Const::CInt64(i64::from(index)) });
                self.push_insn(block, Insn::ArrayAref { array, index })
            }
            SendDirectArg::Constant(value) => {
                self.push_insn(block, Insn::Const { val: Const::Value(value) })
            }
            SendDirectArg::KeywordHash(elements) => {
                let elements = elements
                    .into_iter()
                    .map(|arg| self.emit_send_direct_arg(block, arg, state))
                    .collect();
                self.push_insn(block, Insn::NewHash { elements, state })
            }
            SendDirectArg::RestArray(elements) => {
                let elements = elements
                    .into_iter()
                    .map(|arg| self.emit_send_direct_arg(block, arg, state))
                    .collect();
                self.push_insn(block, Insn::NewArray { elements, state })
            }
        }
    }

    /// Expand the caller splat for the selected length without emitting ArrayAref.
    /// Match vm_args.c's setup_parameters_complex: VM_CALL_ARGS_SPLAT stores the
    /// array separately and argument setup consumes its elements as positional args.
    fn expand_caller_splat_args(caller_args: &CallerArguments, caller_splat: Option<CallerSplat>) -> Vec<SendDirectArg> {
        let Some(splat) = caller_splat else {
            return caller_args.original.iter().copied().map(SendDirectArg::Existing).collect();
        };

        let mut args = Vec::with_capacity(caller_args.original.len() - 1 + splat.length as usize);
        args.extend(caller_args.original[..splat.arg_idx].iter().copied().map(SendDirectArg::Existing));
        args.extend((0..splat.length).map(|index| SendDirectArg::SplatElement { array: splat.array, index }));
        args.extend(caller_args.original[splat.arg_idx + 1..].iter().copied().map(SendDirectArg::Existing));
        args
    }

    /// Select caller-splat lengths for a callsite.
    fn caller_splat_lengths(&self, ci: *const rb_callinfo, recv: InsnId, state: InsnId, profiles: &ProfileOracle) -> Vec<SplatLength> {
        if self.policy.no_side_exits || unsafe { rb_vm_ci_flag(ci) } & VM_CALL_ARGS_SPLAT == 0 {
            return vec![];
        }
        let frame_state = self.frame_state_ref(state);
        let Some(splat_length_summary) = get_or_create_iseq_payload(frame_state.iseq).profile.get_splat_length_summary(frame_state.insn_idx) else {
            return vec![];
        };
        // A single observed length uses the existing guarded specialization without dispatch.
        if splat_length_summary.is_monomorphic() {
            return splat_length_summary.bucket(0).into_iter().collect();
        }
        // Only build length dispatch for polymorphic or skewed-polymorphic profiles.
        // Leave megamorphic profiles, including skewed ones, unspecialized.
        if !(splat_length_summary.is_polymorphic() || splat_length_summary.is_skewed_polymorphic()) {
            return vec![];
        }

        // This lookup only limits CFG expansion to ISEQ callees. type_specialize
        // still checks visibility and installs the method assumptions as before.
        let receiver = self.profile_summary(profiles, recv, state);
        let klass = if receiver.is_monomorphic() || receiver.is_skewed_polymorphic() {
            Some(receiver.bucket(0).class())
        } else {
            self.type_of(recv).runtime_exact_ruby_class()
        };
        let Some(klass) = klass else { return vec![] };
        let mut cme = unsafe { rb_callable_method_entry(klass, vm_ci_mid(ci)) };
        if cme.is_null() { return vec![]; }
        cme = unsafe { rb_check_overloaded_cme(cme, ci) };
        while unsafe { get_cme_def_type(cme) } == VM_METHOD_TYPE_ALIAS {
            cme = unsafe { rb_aliased_callable_method_entry(cme) };
        }
        if unsafe { get_cme_def_type(cme) } != VM_METHOD_TYPE_ISEQ {
            return vec![];
        }
        splat_length_summary.buckets().iter().flatten().copied().collect()
    }

    /// Split one ISEQ receiver arm by length. Misses retain the original splat
    /// operand in the shared fallback; only matched arms may expand its elements.
    fn dispatch_caller_splat(&mut self, mut block: BlockId, send: Insn, lengths: &[SplatLength], fallback_block: BlockId, join_block: BlockId) {
        let Insn::Send { cd, ref args, state, .. } = send else { unreachable!() };
        let ci = unsafe { (*cd).ci };
        let flags = unsafe { rb_vm_ci_flag(ci) };
        let insn_idx = self.frame_state_ref(state).insn_idx() as u32;
        // Unlike argument setup, this still sees trailing block/keyword-splat operands.
        let trailing = usize::from(flags & VM_CALL_ARGS_BLOCKARG != 0) + usize::from(flags & VM_CALL_KW_SPLAT != 0);
        let caller_args = CallerArguments::new(&args[..args.len() - trailing], ci);
        let array = args[caller_args.splat_arg_idx.unwrap()];
        let actual = self.push_insn(block, Insn::ArrayLength { array });
        for (index, &length) in lengths.iter().enumerate() {
            let expected = self.push_insn(block, Insn::Const { val: Const::CInt64(i64::from(length)) });
            let matches = self.push_insn(block, Insn::IsBitEqual { left: actual, right: expected });
            let matched_block = self.new_block(insn_idx);
            let next_block = if index + 1 == lengths.len() { fallback_block } else { self.new_block(insn_idx) };
            self.push_insn(block, Insn::CondBranch {
                val: matches,
                if_true: BranchEdge { target: matched_block, args: vec![] },
                if_false: BranchEdge { target: next_block, args: vec![] },
            });
            let mut selected_send = send.clone();
            if let Insn::Send { caller_splat_length, .. } = &mut selected_send {
                *caller_splat_length = Some(length);
            }
            let result = self.push_insn(matched_block, selected_send);
            self.push_insn(matched_block, Insn::Jump(BranchEdge { target: join_block, args: vec![result] }));
            block = next_block;
        }
    }

    /// Guard the caller-splat length selected for this runtime path.
    fn emit_caller_splat(
        &mut self,
        block: BlockId,
        caller_splat: CallerSplat,
        state: InsnId,
    ) {
        // Re-profile on length mismatches so recompilation can use the updated
        // distribution, including additional lengths observed at this call site.
        let length = self.push_insn(block, Insn::ArrayLength { array: caller_splat.array });
        self.push_insn(block, Insn::GuardBitEquals {
            val: length,
            expected: Const::CInt64(i64::from(caller_splat.length)),
            reason: Box::new(SideExitReason::CallerSplatLengthMismatch),
            state,
            recompile: Some(Recompile),
        });

        // An empty splat cannot end in a ruby2_keywords hash, so skip
        // that runtime check when the profiled length is zero.
        if caller_splat.length != 0 {
            // A ruby2_keywords hash changes how the VM interprets the final splat
            // element. Recompilation would produce the same length-based plan, so
            // side-exit without recompiling when one is present.
            let ruby2_keywords_splat = self.push_insn(block, Insn::CCall {
                cfunc: rb_jit_ruby2_keywords_splat_p as *const u8,
                recv: caller_splat.array,
                args: vec![],
                name: ID!(rb_jit_ruby2_keywords_splat_p),
                owner: Qnil,
                return_type: types::CInt64,
                elidable: false,
            });
            self.push_insn(block, Insn::GuardBitEquals {
                val: ruby2_keywords_splat,
                expected: Const::CInt64(0),
                reason: Box::new(SideExitReason::CallerSplatRuby2Keywords),
                state,
                recompile: None,
            });
        }
    }

    /// Reorder keyword arguments to match the callee's expected order, and synthesize
    /// default values for any optional keywords not provided by the caller.
    ///
    /// The output always contains all of the callee's keyword arguments (required + optional),
    /// so the returned vec may be larger than the input args.
    ///
    /// Returns Ok with (processed_args, kw_bits) if successful, or Err with the fallback reason if not.
    /// - kw_bits: bitmask indicating which optional keywords were NOT provided by the caller
    ///            (used by checkkeyword to determine if non-constant defaults need evaluation)
    fn plan_send_direct_keyword_arguments(
        args: Vec<SendDirectArg>,
        caller_args: &CallerArguments,
        iseq: IseqPtr,
    ) -> Result<(Vec<SendDirectArg>, u32), SendFallbackReason> {
        let kwarg = caller_args.kwarg;
        let params = unsafe { iseq.params() };
        if !params.flags.has_kw() && !params.flags.has_kwrest() {
            if kwarg.is_null() {
                // Neither caller nor callee have keywords - nothing to do
                return Ok((args, 0));
            }

            if caller_args.flags & VM_CALL_KW_SPLAT != 0 {
                // Caller **kw is one runtime Hash, not explicit keyword slots, so
                // there is no static key/value list to repack here.
                return Err(SendDirectKeywordMismatch);
            }

            if params.flags.accepts_no_kwarg() || params.flags.ruby2_keywords() {
                // These callee modes need VM keyword setup even without a keyword table:
                // **nil rejects keywords, and ruby2_keywords requires RHASH_PASS_AS_KEYWORDS.
                return Err(SendDirectKeywordMismatch);
            }

            // Match vm_args.c's setup_parameters_complex via args_kw_argv_to_hash:
            // explicit caller keywords passed to a method with no keyword table
            // become one final positional Hash before regular parameter setup.
            let caller_kw_count = unsafe { get_cikw_keyword_len(kwarg) } as usize;
            let kw_args_start = args.len() - caller_kw_count;
            let mut processed_args = args;
            let keyword_values = processed_args.split_off(kw_args_start);
            let mut elements = Vec::with_capacity(caller_kw_count * 2);
            for (i, value) in keyword_values.into_iter().enumerate() {
                let keyword = unsafe { get_cikw_keywords_idx(kwarg, i as i32) };
                elements.push(SendDirectArg::Constant(keyword));
                elements.push(value);
            }

            processed_args.push(SendDirectArg::KeywordHash(elements));
            return Ok((processed_args, 0));
        }

        // kwarg may be null if caller passes no keywords but callee has optional keywords
        let caller_kw_count = if kwarg.is_null() { 0 } else { (unsafe { get_cikw_keyword_len(kwarg) }) as usize };
        let callee_kw_count = unsafe { rb_get_iseq_body_param_kw_num(iseq) } as usize;

        // When there are 31+ keywords, CRuby uses a hash instead of a fixnum bitmask
        // for kw_bits. Fall back to VM dispatch for this rare case.
        if callee_kw_count >= VM_KW_SPECIFIED_BITS_MAX as usize {
            return Err(SendDirectTooManyKeywords);
        }

        let callee_kw_required = unsafe { rb_get_iseq_body_param_kw_required_num(iseq) } as usize;
        let callee_kw_table = unsafe { rb_get_iseq_body_param_keyword_table(iseq) };
        let default_values = unsafe { rb_get_iseq_body_param_kw_default_values(iseq) };

        // Caller can't provide more keywords than callee expects (no **kwrest support yet).
        if caller_kw_count > callee_kw_count {
            return Err(SendDirectKeywordCountMismatch);
        }

        // The keyword arguments are the last arguments in the args vector.
        let kw_args_start = args.len() - caller_kw_count;

        // Build a mapping from caller keywords to their positions.
        let mut caller_kw_order: Vec<ID> = Vec::with_capacity(caller_kw_count);
        if !kwarg.is_null() {
            for i in 0..caller_kw_count {
                let sym = unsafe { get_cikw_keywords_idx(kwarg, i as i32) };
                let id = unsafe { rb_sym2id(sym) };
                caller_kw_order.push(id);
            }
        }

        // Verify all caller keywords are expected by callee (no unknown keywords).
        // Without **kwrest, unexpected keywords should raise ArgumentError at runtime.
        for &caller_id in &caller_kw_order {
            let mut found = false;
            for i in 0..callee_kw_count {
                let expected_id = unsafe { *callee_kw_table.add(i) };
                if caller_id == expected_id {
                    found = true;
                    break;
                }
            }
            if !found {
                // Caller is passing an unknown keyword - this will raise ArgumentError.
                // Fall back to VM dispatch to handle the error.
                return Err(SendDirectKeywordMismatch);
            }
        }

        // Move caller keyword values out of the positional prefix. Wrap them in
        // Option so reordering can take each value without cloning it.
        let mut processed_args = args;
        let keyword_values = processed_args.split_off(kw_args_start);
        let mut keyword_values: Vec<_> = keyword_values.into_iter().map(Some).collect();

        // Reorder keyword arguments to match callee expectation.
        // Track which optional keywords were not provided via kw_bits.
        let mut kw_bits: u32 = 0;
        let mut reordered_kw_args = Vec::with_capacity(callee_kw_count);
        for i in 0..callee_kw_count {
            let expected_id = unsafe { *callee_kw_table.add(i) };

            // Find where this keyword is in the caller's order
            let mut found = false;
            for (j, &caller_id) in caller_kw_order.iter().enumerate() {
                if caller_id == expected_id {
                    reordered_kw_args.push(keyword_values[j].take().unwrap());
                    found = true;
                    break;
                }
            }

            if !found {
                // Required keyword not provided by caller which will raise an ArgumentError.
                if i < callee_kw_required {
                    return Err(SendDirectMissingKeyword);
                }

                // Optional keyword not provided - use default value
                let default_idx = i - callee_kw_required;
                let default_value = unsafe { *default_values.add(default_idx) };

                if default_value == Qundef {
                    // Non-constant default (e.g., `def foo(a: compute())`).
                    // Set the bit so checkkeyword knows to evaluate the default at runtime.
                    // Push Qnil as a placeholder; the callee's checkkeyword will detect this
                    // and branch to evaluate the default expression.
                    kw_bits |= 1 << default_idx;
                    reordered_kw_args.push(SendDirectArg::Constant(Qnil));
                } else {
                    // Constant default value - use it directly
                    reordered_kw_args.push(SendDirectArg::Constant(default_value));
                }
            }
        }

        // Replace the keyword arguments with the reordered ones.
        processed_args.extend(reordered_kw_args);
        Ok((processed_args, kw_bits))
    }

    /// Compute the positional optional entry index and pack positional arguments
    /// into a rest array when the callee has a *rest parameter.
    /// Mirrors vm_args.c's setup_parameters_complex / args_setup_rest_parameter:
    /// positional arguments between required/optional and post parameters become
    /// the callee's *rest array before entering the method body.
    ///
    /// The input args must already have keyword arguments normalized to the callee's
    /// keyword table order by plan_send_direct_keyword_arguments. This function only reshapes
    /// the positional section before those keyword slots.
    ///
    /// Returns Ok with (processed_args, jit_entry_idx) if successful, or Err with
    /// the fallback reason if direct send isn't possible.
    /// - processed_args: arguments to use for SendDirect after optional rest packing
    /// - jit_entry_idx: number of positional optional parameters provided by the caller
    fn plan_send_direct_rest_parameter(
        args: Vec<SendDirectArg>,
        iseq: IseqPtr,
    ) -> Result<(Vec<SendDirectArg>, u16), SendFallbackReason> {
        let params = unsafe { iseq.params() };
        let lead_num = params.lead_num as usize;
        let opt_num = params.opt_num as usize;
        let post_num = params.post_num as usize;
        let kw_num = callee_kw_num(iseq);

        let positional_argc = args.len().checked_sub(kw_num).ok_or(ArgcParamMismatch)?;
        let min_positional_argc = lead_num + post_num;
        if positional_argc < min_positional_argc { return Err(ArgcParamMismatch); }

        // For computing the optional positional entry point, only count positional
        // args and exclude the always-present lead and post slots. Do this before
        // rest packing changes the SendDirect argument count.
        // See: vm_args.c's setup_parameters_complex and args_setup_opt_parameters.
        let passed_opt_num = (positional_argc - min_positional_argc).min(opt_num);
        let jit_entry_idx = passed_opt_num.try_into().map_err(|_| OperandTooLarge)?;

        // Methods without *rest still need the jit_entry_idx computed above,
        // but their positional args do not need repacking.
        if !params.flags.has_rest() {
            return Ok((args, jit_entry_idx));
        }

        // Rebuild [lead, filled opts, rest elements..., post, kw...] into the
        // argument shape expected by SendDirect:
        // [lead, filled opts, rest array, post, kw...].
        let rest_start = lead_num + passed_opt_num;
        let rest_end = positional_argc - post_num;
        let mut packed_args = args;
        let mut rest_elements = packed_args.split_off(rest_start);
        let suffix = rest_elements.split_off(rest_end - rest_start);
        packed_args.push(SendDirectArg::RestArray(rest_elements));
        packed_args.extend(suffix);

        Ok((packed_args, jit_entry_idx))
    }

    /// Resolve the receiver type for method dispatch optimization.
    ///
    /// Takes the receiver's Type, receiver HIR instruction, and ISEQ instruction index.
    /// First checks if the receiver's class is statically known, otherwise consults profile data.
    ///
    /// Returns:
    /// - `StaticallyKnown` if the receiver's exact class is known at compile-time
    /// - Result of [`Self::resolve_receiver_type_from_profile`] if we need to check profile data
    fn resolve_receiver_type(&self, recv: InsnId, recv_type: Type, state: InsnId) -> ReceiverTypeResolution {
        // Float has no subclasses and no shapes; method lookup depends solely on rb_cFloat.
        // Avoid narrowing a statically known Float (e.g. BoxFloat) to Flonum via the profile,
        // which would side-exit on HeapFloat (-0.0, subnormals) and keep intermediate BoxFloats live.
        if !recv_type.bit_equal(types::Empty) && recv_type.is_subtype(types::Float) {
            return ReceiverTypeResolution::StaticallyKnown { class: unsafe { rb_cFloat } };
        }
        match self.resolve_receiver_type_from_profile(recv, state) {
            resolution@(ReceiverTypeResolution::NoProfile
                | ReceiverTypeResolution::Polymorphic
                | ReceiverTypeResolution::Megamorphic) => {
                // Use known type information as a fallback because it doesn't have shape
                // information (and we can generally eliminate duplicate guards).
                if let Some(class) = recv_type.runtime_exact_ruby_class() {
                    ReceiverTypeResolution::StaticallyKnown { class }
                } else {
                    resolution
                }
            }
            resolution => resolution,
        }
    }

    fn profile_summary(&self, profiles: &ProfileOracle, recv: InsnId, state: InsnId) -> TypeDistributionSummary {
        let Some(entries) = profiles.get(state) else {
            return TypeDistributionSummary::empty();
        };
        let recv = self.chase_insn(recv);
        for (entry_insn, entry_type_summary) in entries {
            if self.chase_insn(*entry_insn) == recv {
                return entry_type_summary.clone();
            }
        }
        TypeDistributionSummary::empty()
    }

    fn polymorphic_summary(&self, profiles: &ProfileOracle, recv: InsnId, state: InsnId) -> Option<TypeDistributionSummary> {
        let Some(entries) = profiles.get(state) else {
            return None;
        };
        let recv = self.chase_insn(recv);
        for (entry_insn, entry_type_summary) in entries {
            if self.chase_insn(*entry_insn) == recv {
                // Don't split a send by receiver types that resolve methods by the same class
                if (entry_type_summary.is_polymorphic() || entry_type_summary.is_skewed_polymorphic())
                    && Self::single_class_ignoring_slot_size(entry_type_summary.buckets()).is_none()
                    && !Self::buckets_are_all_float(entry_type_summary.buckets()) {
                    return Some(entry_type_summary.clone());
                }
                return None;
            }
        }
        None
    }

    /// Interpolate an Integer or a Module like vm_objtostring(): when its #to_s is the original
    /// Integer#to_s or Module#to_s (check_cfunc(), so a refined or redefined #to_s takes the send
    /// path), use rb_fix_to_s(), which returns a shared frozen string for 0..9, or the module's
    /// frozen name. Sending #to_s would allocate a new string.
    fn try_objtostring_cfunc(&mut self, block: BlockId, recv: InsnId, profiled_type: ProfiledType, cd: *const rb_call_data, state: InsnId) -> Option<InsnId> {
        let klass = profiled_type.class();
        let method_id = unsafe { rb_vm_ci_mid((*cd).ci) };
        if profiled_type.is_fixnum() {
            let cme = unsafe { rb_callable_method_entry(klass, method_id) };
            if !unsafe { rb_zjit_cme_is_cfunc(cme, rb_int_to_s as *const c_void) } || !self.assume_no_singleton_classes(block, klass, state) {
                return None;
            }
            self.gen_patch_points_for_optimized_ccall(block, klass, method_id, cme, state);
            let recv = self.push_insn(block, Insn::GuardType { val: recv, guard_type: Type::from_profiled_type(profiled_type), state, recompile: None });
            Some(self.push_insn(block, Insn::FixnumToString { val: recv, state }))
        } else if !self.policy.no_side_exits && !profiled_type.flags().is_immediate() && klass.is_subclass_of(unsafe { rb_cModule }) == ClassRelationship::Subclass {
            let cme = unsafe { rb_callable_method_entry(klass, method_id) };
            if !unsafe { rb_zjit_cme_is_cfunc(cme, rb_mod_to_s as *const c_void) } || !self.assume_no_singleton_classes(block, klass, state) {
                return None;
            }
            self.gen_patch_points_for_optimized_ccall(block, klass, method_id, cme, state);
            let recv = self.push_insn(block, Insn::GuardType { val: recv, guard_type: Type::from_profiled_type(profiled_type), state, recompile: None });
            // rb_mod_name() doesn't allocate. An anonymous module has no name, and its #to_s can
            // call #inspect, so it side-exits and recompiles, and the last version sends #to_s. A
            // temporary name can be a String subclass.
            let name = self.push_insn(block, Insn::CCall {
                cfunc: rb_mod_name as *const u8,
                recv,
                args: vec![],
                name: ID!(rb_mod_name),
                owner: Qnil,
                return_type: types::String.union(types::NilClass),
                elidable: true,
            });
            Some(self.push_insn(block, Insn::GuardType { val: name, guard_type: types::String, state, recompile: Some(Recompile) }))
        } else {
            None
        }
    }

    fn monomorphic_summary(&self, profiles: &ProfileOracle, recv: InsnId, state: InsnId) -> Option<ProfiledType> {
        let Some(entries) = profiles.get(state) else {
            return None;
        };
        let recv = self.chase_insn(recv);
        for (entry_insn, entry_type_summary) in entries {
            if self.chase_insn(*entry_insn) == recv {
                if entry_type_summary.is_monomorphic() {
                    return Some(entry_type_summary.bucket(0));
                }
                return None;
            }
        }
        None
    }

    /// Resolve the receiver type for method dispatch optimization from profile data.
    ///
    /// Returns:
    /// - `Monomorphic`/`SkewedPolymorphic` if we have usable profile data
    /// - `Polymorphic` if the receiver has multiple types
    /// - `Megamorphic`/`SkewedMegamorphic` if the receiver has too many types to optimize
    ///   (SkewedMegamorphic may be optimized in the future, but for now we don't)
    /// - `NoProfile` if we have no type information
    fn resolve_receiver_type_from_profile(&self, recv: InsnId, state: InsnId) -> ReceiverTypeResolution {
        let Some(profiles) = self.profiles.as_ref() else {
            return ReceiverTypeResolution::NoProfile;
        };
        let Some(entries) = profiles.get(state) else {
            return ReceiverTypeResolution::NoProfile;
        };
        let recv = self.chase_insn(recv);

        for (entry_insn, entry_type_summary) in entries {
            if self.chase_insn(*entry_insn) == recv {
                // Method lookup depends only on the class. Strings, Arrays, and Hashes of one class can be profiled
                // as different types when their slot sizes differ, but we don't need to split them.
                if entry_type_summary.is_polymorphic() || entry_type_summary.is_skewed_polymorphic() {
                    if let Some(profiled_type) = Self::single_class_ignoring_slot_size(entry_type_summary.buckets()) {
                        return ReceiverTypeResolution::Monomorphic { profiled_type };
                    }
                    // Flonum and HeapFloat share rb_cFloat for method dispatch; treat a mix of
                    // both as monomorphic so guard_send_receiver can guard on types::Float.
                    if Self::buckets_are_all_float(entry_type_summary.buckets()) {
                        return ReceiverTypeResolution::Monomorphic { profiled_type: entry_type_summary.bucket(0) };
                    }
                }
                if entry_type_summary.is_monomorphic() {
                    let profiled_type = entry_type_summary.bucket(0);
                    return ReceiverTypeResolution::Monomorphic { profiled_type };
                } else if entry_type_summary.is_skewed_polymorphic() {
                    let profiled_type = entry_type_summary.bucket(0);
                    return ReceiverTypeResolution::SkewedPolymorphic { profiled_type };
                } else if entry_type_summary.is_skewed_megamorphic() {
                    let profiled_type = entry_type_summary.bucket(0);
                    return ReceiverTypeResolution::SkewedMegamorphic { profiled_type };
                } else if entry_type_summary.is_polymorphic() {
                    return ReceiverTypeResolution::Polymorphic;
                } else if entry_type_summary.is_megamorphic() {
                    return ReceiverTypeResolution::Megamorphic;
                }
            }
        }

        ReceiverTypeResolution::NoProfile
    }

    /// If every profiled type is a String, Array, or Hash of the same class and flags, differing
    /// only in its shape ID (which depends on the slot size), return the first one.
    fn single_class_ignoring_slot_size(buckets: &[ProfiledType]) -> Option<ProfiledType> {
        let mut types = buckets.iter();
        let first = *types.next()?;
        if first.flags().is_immediate() || first.flags().is_t_object()
            || !Type::from_profiled_type(first).is_subtype(types::String.union(types::Array).union(types::Hash)) {
            return None;
        }
        types.all(|other| other.class() == first.class() && other.flags() == first.flags())
            .then_some(first)
    }

    pub fn assume_expected_cfunc(&mut self, block: BlockId, class: VALUE, method_id: ID, cfunc: *mut c_void, state: InsnId) -> bool {
        let cme = unsafe { rb_callable_method_entry(class, method_id) };
        if cme.is_null() { return false; }
        let def_type = unsafe { get_cme_def_type(cme) };
        if def_type != VM_METHOD_TYPE_CFUNC { return false; }
        if unsafe { get_mct_func(get_cme_def_body_cfunc(cme)) } != cfunc {
            return false;
        }
        self.gen_patch_points_for_optimized_ccall(block, class, method_id, cme, state);
        if !self.assume_no_singleton_classes(block, class, state) {
            return false;
        }
        true
    }

    /// Assume that instances of `klass` don't respond to `method`, so that probing for it with
    /// `rb_respond_to()` or `rb_check_funcall()` calls no Ruby method.
    /// * If the method is defined, return `false`.
    /// * If `respond_to?`, `respond_to_missing?`, or `method_missing`, which those probes consult
    ///   for an undefined method, is not the default definition, return `false`.
    /// * Otherwise, if the class has no singleton class descendants, cache the negative lookup in
    ///   a CME and emit MethodRedefined PatchPoints for it and for those hooks.
    pub fn assume_method_not_defined(&mut self, block: BlockId, klass: VALUE, method: ID, state: InsnId) -> bool {
        let cme = unsafe { rb_callable_method_entry_or_negative(klass, method) };
        if cme.is_null() { return false; }
        if !unsafe { rb_zjit_callable_method_entry_is_undefined(cme) } { return false; }
        let hooks = [ID!(respond_to), ID!(respond_to_missing), ID!(method_missing)];
        if !hooks.iter().all(|&hook| unsafe { rb_method_basic_definition_p(klass, hook) } != 0) {
            return false;
        }
        if !self.assume_no_singleton_classes(block, klass, state) { return false; }
        // Cache the negative lookup
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method, cme }, state });
        for hook in hooks {
            let cme = unsafe { rb_callable_method_entry(klass, hook) };
            self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: hook, cme }, state });
        }
        true
    }

    pub fn likely_a(&self, val: InsnId, ty: Type, state: InsnId) -> bool {
        if self.type_of(val).is_subtype(ty) {
            return true;
        }
        if let Some(profiled_type) = self.profiled_type_of_at(val, state) {
            if Type::from_profiled_type(profiled_type).is_subtype(ty) {
                return true;
            }
        }
        // A polymorphic profile is still likely a `ty` if every type it saw is one,
        // e.g. a String and a String subclass for `ty` = String.
        self.profiled_type_union_at(val, state).is_some_and(|union| union.is_subtype(ty))
    }

    /// Union of the types in `insn`'s profile at `state`, if the profile has a complete record of all types observed (i.e. not megamorphic).
    pub fn profiled_type_union_at(&self, insn: InsnId, state: InsnId) -> Option<Type> {
        let summary = self.profile_summary(self.profiles.as_ref()?, insn, state);
        // A megamorphic profile counts some of its types only in `other`, not in the buckets
        if summary.is_megamorphic() || summary.is_skewed_megamorphic() {
            return None;
        }
        summary.buckets().iter()
            .map(|&profiled_type| Type::from_profiled_type(profiled_type))
            .reduce(|acc, ty| acc.union(ty))
    }

    /// Guard that `val` is a `guard_type`, unless it is already known to be one.
    pub fn coerce_to(&mut self, block: BlockId, val: InsnId, guard_type: Type, state: InsnId) -> InsnId {
        if self.is_a(val, guard_type) { return val; }
        self.guard_type_recompile(block, val, guard_type, state, Recompile)
    }

    pub fn guard_type_recompile(&mut self, block: BlockId, val: InsnId, guard_type: Type, state: InsnId, recompile: Recompile) -> InsnId {
        let result = self.push_insn(block, Insn::GuardType { val, guard_type, state, recompile: Some(recompile) });
        self.insn_types[result] = self.infer_type(result);
        result
    }

    fn count_complex_call_features(&mut self, block: BlockId, send: InsnId, ci_flags: c_uint, state: InsnId) {
        use Counter::*;
        if 0 != ci_flags & VM_CALL_ARGS_SPLAT {
            self.count_send(block, send, complex_arg_pass_caller_splat);
            self.count_caller_splat_profile(block, send, state);
        }
        if 0 != ci_flags & VM_CALL_ARGS_BLOCKARG  { self.count_send(block, send, complex_arg_pass_caller_blockarg);   }
        if 0 != ci_flags & VM_CALL_KWARG          { self.count_send(block, send, complex_arg_pass_caller_kwarg);      }
        if 0 != ci_flags & VM_CALL_KW_SPLAT       { self.count_send(block, send, complex_arg_pass_caller_kw_splat);   }
        if 0 != ci_flags & VM_CALL_TAILCALL       { self.count_send(block, send, complex_arg_pass_caller_tailcall);   }
        if 0 != ci_flags & VM_CALL_SUPER          { self.count_send(block, send, complex_arg_pass_caller_super);      }
        if 0 != ci_flags & VM_CALL_ZSUPER         { self.count_send(block, send, complex_arg_pass_caller_zsuper);     }
        if 0 != ci_flags & VM_CALL_FORWARDING     { self.count_send(block, send, complex_arg_pass_caller_forwarding); }
    }

    fn count_caller_splat_profile(&mut self, block: BlockId, send: InsnId, state: InsnId) {
        let (iseq, insn_idx) = {
            let frame_state = self.frame_state_ref(state);
            (frame_state.iseq, frame_state.insn_idx)
        };
        let summary = get_or_create_iseq_payload(iseq).profile.get_splat_length_summary(insn_idx);
        let counter = match summary {
            None => Counter::caller_splat_profile_no_profiles,
            Some(summary) if summary.is_monomorphic() => Counter::caller_splat_profile_monomorphic,
            Some(summary) if summary.is_polymorphic() => Counter::caller_splat_profile_polymorphic,
            Some(summary) if summary.is_skewed_polymorphic() => Counter::caller_splat_profile_skewed_polymorphic,
            Some(summary) if summary.is_megamorphic() => Counter::caller_splat_profile_megamorphic,
            Some(summary) if summary.is_skewed_megamorphic() => Counter::caller_splat_profile_skewed_megamorphic,
            Some(_) => unreachable!(),
        };
        self.count_send(block, send, counter);
    }

    pub fn try_inline_object_alloc(&mut self, block: BlockId, recv: InsnId, state: InsnId) -> Option<InsnId> {
        let recv_type = self.type_of(recv);
        if recv_type.is_subtype(types::Class) {
            if let Some(class) = recv_type.ruby_object() {
                // See class_get_alloc_func in object.c; if the class isn't initialized, is
                // a singleton class, or has a custom allocator, ObjectAlloc might raise an
                // exception or run arbitrary code.
                if class_has_leaf_allocator(class) {
                    return Some(self.push_insn(block, Insn::ObjectAllocClass { class, state }));
                }
            }
        }
        None
    }

    pub fn load_rbasic_flags(&mut self, block: BlockId, recv: InsnId) -> InsnId {
        // Technically this also includes the shape (_shape_id) because the (shape, flags) tuple is
        // a (u32, u32) inside a u64 at RUBY_OFFSET_RBASIC_FLAGS (offset 0). It's fine to load the
        // shape alongside the flags, but make sure not to *store* the shape accidentally by
        // writing a u64.
        self.load_field(block, recv, FieldName::RBASIC_FLAGS, RUBY_OFFSET_RBASIC_FLAGS, types::CUInt64)
    }

    fn load_ep_flags(&mut self, block: BlockId, ep: InsnId) -> InsnId {
        self.load_ep_env_field(block, ep, EnvField::Flags, types::CUInt64)
    }

    pub fn load_ep_env_field(&mut self, block: BlockId, ep: InsnId, field: EnvField, return_type: Type) -> InsnId {
        self.load_field(block, ep, FieldName::Env(field), field.disp(), return_type)
    }

    fn store_ep_env_field(&mut self, block: BlockId, ep: InsnId, field: EnvField, val: InsnId) {
        self.push_insn(block, Insn::StoreField { recv: ep, id: FieldName::Env(field), offset: field.disp(), val, num_bits: VALUE_BITS });
    }

    pub fn guard_not_frozen(&mut self, block: BlockId, recv: InsnId, state: InsnId) {
        let flags = self.load_rbasic_flags(block, recv);
        self.push_insn(block, Insn::GuardNoBitsSet { val: flags, mask: Const::CUInt64(RUBY_FL_FREEZE as u64), mask_name: Some(ID!(RUBY_FL_FREEZE)), reason: Box::new(SideExitReason::GuardNotFrozen), state });
    }

    pub fn guard_not_shared(&mut self, block: BlockId, recv: InsnId, state: InsnId) {
        let flags = self.load_rbasic_flags(block, recv);
        self.push_insn(block, Insn::GuardNoBitsSet { val: flags, mask: Const::CUInt64(RUBY_ELTS_SHARED as u64), mask_name: Some(ID!(RUBY_ELTS_SHARED)), reason: Box::new(SideExitReason::GuardNotShared), state });
    }

    /// Guard that the string is not frozen, chilled, tmp-locked, or shared, so that modifying it doesn't warn, raise, or allocate.
    pub fn guard_str_independent(&mut self, block: BlockId, recv: InsnId, state: InsnId) {
        let flags = self.load_rbasic_flags(block, recv);
        self.push_insn(block, Insn::GuardNoBitsSet { val: flags, mask: Const::CUInt64(RSTRING_DEPENDANT_MASK as u64), mask_name: Some(ID!(STR_DEPENDANT_MASK)), reason: Box::new(SideExitReason::GuardStrIndependent), state });
    }

    /// `iseq` is the ISEQ whose bytecode we're translating. During inlining that's the
    /// callee, not `self.iseq`. Looking up a local name starts at that ISEQ and walks
    /// `level` parents to find the local table that owns the offset.
    /// Using the caller's table can name a different local or fail the bounds check in
    /// `LocalEPOffset::to_local_idx` if the offset falls outside that table.
    fn get_local_from_ep(
        &mut self,
        block: BlockId,
        iseq: IseqPtr,
        ep: InsnId,
        ep_offset: LocalEPOffset,
        level: u32,
        return_type: Type,
    ) -> InsnId {
        let local_id = get_local_var_id(iseq, level, ep_offset);
        self.load_field(block, ep, local_id.into(), ep_offset.ep_disp(), return_type)
    }

    /// See `get_local_from_ep` for why `iseq` is threaded through explicitly rather
    /// than read from `self.iseq`.
    fn get_local_from_sp(
        &mut self,
        block: BlockId,
        iseq: IseqPtr,
        sp: InsnId,
        ep_offset: LocalEPOffset,
        return_type: Type,
    ) -> InsnId {
        let local_id = get_local_var_id(iseq, 0, ep_offset);
        self.load_field(block, sp, local_id.into(), ep_offset.bp_disp(), return_type)
    }

    /// Try to inline a builtin call into HIR. When inlining fails and we really do emit the
    /// `InvokeBuiltin`, we also emit spills for locals so `Primitive.cexpr!` and friends can read
    /// all Ruby locals as C locals.
    fn try_inline_invoke_builtin(&mut self, block: BlockId, mut insn: Insn) -> InsnId {
        let Insn::InvokeBuiltin { bf, recv, ref args, state, leaf, .. } = insn else {
            panic!("try_inline_invoke_builtin called with non-InvokeBuiltin instruction");
        };
        let props = ZJITState::get_method_annotations().get_builtin_properties(bf).unwrap_or_default();
        // Try inlining the cfunc into HIR
        let tmp_block = self.new_block(u32::MAX);
        if let Some(replacement) = (props.inline)(self, tmp_block, recv, &args, state) {
            // Copy contents of tmp_block to block
            assert_ne!(block, tmp_block);
            let insns = std::mem::take(&mut self.blocks[tmp_block].insns);
            self.blocks[block].insns.extend(insns);
            self.count(block, Counter::inline_cfunc_optimized_send_count);
            if self.type_of(replacement).bit_equal(types::Any) {
                // Not set yet; infer type
                self.insn_types[replacement] = self.infer_type(replacement);
            }
            self.remove_block(tmp_block);
            return replacement;
        }
        // We're really calling the builtin, so put the locals it can read in memory.
        if !leaf {
            let pre_call_state = self.frame_state(state);
            let mut all_locals = LocalSet::with_capacity(pre_call_state.locals.len());
            all_locals.insert_all();
            let ep_escaped = iseq_ep_escaped(pre_call_state.iseq);
            if let Some(spilled_state) = self.spill_locals(block, &pre_call_state, all_locals, ep_escaped) {
                let Insn::InvokeBuiltin { state, .. } = &mut insn else { unreachable!() };
                *state = spilled_state;
            }
        }
        self.push_insn(block, insn)
    }

    /// Try trivially inlining the method. If we can't, emit a SendDirect instruction instead and
    /// leave it to the general-purpose inliner to handle.
    fn try_inline_send_direct(&mut self, block: BlockId, insn: Insn) -> InsnId {
        let Insn::SendDirect(data) = &insn else {
            panic!("try_inline_send_direct called with non-SendDirect instruction");
        };
        let recv = data.recv;
        let iseq = data.iseq;
        let cd = data.cd;
        let state = data.state;
        let args = &data.args;
        // The trivial inliner runs first to handle simple cases (constant returns,
        // parameter returns, etc.) without frame push/pop overhead. The general
        // inliner then handles more complex methods that require full inlining.
        let call_info = unsafe { (*cd).ci };
        let ci_flags = unsafe { vm_ci_flag(call_info) };
        // .send call is not currently supported for builtins
        if ci_flags & VM_CALL_OPT_SEND != 0 {
            return self.push_insn(block, insn);
        }
        let Some(value) = iseq_get_return_value(iseq, None, ci_flags) else {
            return self.push_insn(block, insn);
        };
        match value {
            IseqReturn::LocalVariable(idx) => {
                // A local that isn't a parameter has no argument to return, so leave the call alone.
                let callee_args = ArgumentLayout::new(iseq, data.jit_entry_idx.to_usize());
                let Some(arg) = callee_args.packed_arg(idx.to_usize(), args) else {
                    return self.push_insn(block, insn);
                };
                self.count(block, Counter::inline_iseq_optimized_send_count);
                arg
            }
            IseqReturn::Value(value) => {
                self.count(block, Counter::inline_iseq_optimized_send_count);
                self.push_insn(block, Insn::Const { val: Const::Value(value) })
            }
            IseqReturn::Receiver => {
                self.count(block, Counter::inline_iseq_optimized_send_count);
                recv
            }
            IseqReturn::InvokeLeafBuiltin(bf, return_type) => {
                self.count(block, Counter::inline_iseq_optimized_send_count);
                self.try_inline_invoke_builtin(block, Insn::InvokeBuiltin {
                    bf,
                    recv,
                    args: vec![recv],
                    state,
                    leaf: true,
                    return_type,
                })
            }
        }
    }

    fn buckets_are_all_float(buckets: &[ProfiledType]) -> bool {
        !buckets.is_empty() && buckets.iter().all(|&pt| Type::from_profiled_type(pt).is_subtype(types::Float))
    }

    /// True if profiling for `insn` at `state` saw Float values that include HeapFloat (not just Flonum).
    pub fn has_mixed_float_profile(&self, insn: InsnId, state: InsnId) -> bool {
        self.profiled_type_union_at(insn, state)
            .is_some_and(|u| u.is_subtype(types::Float) && !u.is_subtype(types::Flonum))
    }

    /// Guard the receiver's profiled type if we don't know it already.
    fn guard_send_receiver(&mut self, block: BlockId, send: &SendSpecialization) -> InsnId {
        match send.profiled_type {
            Some(profiled_type) => {
                let mut guard_type = Type::from_profiled_type(profiled_type);
                // If profiling saw both Flonum and HeapFloat, guard on Float instead of Flonum
                // so HeapFloats (-0.0, subnormals) don't trigger repeated side exits.
                if guard_type.is_subtype(types::Float) && self.has_mixed_float_profile(send.recv, send.state) {
                    guard_type = types::Float;
                }
                self.guard_type_recompile(block, send.recv, guard_type, send.state, Recompile)
            }
            None => send.recv,
        }
    }

    /// Try to specialize the Send `insn_id` for receivers of class `klass`. `profiled_type` is the
    /// profiled receiver type to guard on, or None if `klass` is known statically. Returns the
    /// continuation block and replacement on success, or fallback reason on failure.
    fn type_specialize_send(&mut self, block: BlockId, insn_id: InsnId, klass: VALUE, profiled_type: Option<ProfiledType>) -> Result<(BlockId, InsnId), SendFallbackReason> {
        let (recv, cd, state, send_block, caller_splat_length, args) = match self.resolve(insn_id).insn(self) {
            &Insn::Send { recv, cd, state, block, caller_splat_length, ref args, .. } => (recv, cd, state, block, caller_splat_length, args.to_vec()),
            insn => panic!("Expected Send instruction, got {insn:?}"),
        };
        let ci = unsafe { (*cd).ci }; // info about the call site

        let flags = unsafe { rb_vm_ci_flag(ci) };

        let mid = unsafe { vm_ci_mid(ci) };
        // Do method lookup
        let mut cme = unsafe { rb_callable_method_entry(klass, mid) };
        if cme.is_null() {
            return Err(SendNotOptimizedMethodType(MethodType::Null));
        }
        // Load an overloaded cme if applicable. See vm_search_cc().
        // It allows you to use a faster ISEQ if possible.
        cme = unsafe { rb_check_overloaded_cme(cme, ci) };
        let visibility = unsafe { METHOD_ENTRY_VISI(cme) };
        match (visibility, flags & VM_CALL_FCALL != 0) {
            (METHOD_VISI_PUBLIC, _) => {}
            (METHOD_VISI_PRIVATE, true) => {}
            (METHOD_VISI_PROTECTED, true) => {}
            _ => return Err(SendNotOptimizedNeedPermission),
        }
        // Guard the lookup entry: re-aliasing invalidates it, not the resolved target.
        let lookup_cme = cme;
        let mut def_type = unsafe { get_cme_def_type(cme) };
        while def_type == VM_METHOD_TYPE_ALIAS {
            cme = unsafe { rb_aliased_callable_method_entry(cme) };
            def_type = unsafe { get_cme_def_type(cme) };
        }

        // If the call site info indicates that the call site has overly complex arguments, then do not optimize into a `SendDirect`.
        // Optimized methods(`VM_METHOD_TYPE_OPTIMIZED`) and C methods handle their own argument constraints (e.g., kw_splat for Proc call).
        // ISEQ methods check after handling a nil or Proc block arg.
        if def_type != VM_METHOD_TYPE_ISEQ && def_type != VM_METHOD_TYPE_OPTIMIZED && def_type != VM_METHOD_TYPE_CFUNC && unspecializable_call_type(flags) {
            self.count_complex_call_features(block, insn_id, flags, state);
            return Err(ComplexArgPass);
        }

        let has_block = send_block.is_some();
        let send = SendSpecialization { insn_id, recv, cd, ci, flags, mid, args, send_block, caller_splat_length, state, klass, profiled_type, lookup_cme, cme };
        match def_type {
            VM_METHOD_TYPE_ISEQ => return self.type_specialize_iseq(block, send),
            VM_METHOD_TYPE_BMETHOD if !has_block => self.type_specialize_bmethod(block, send),
            VM_METHOD_TYPE_IVAR if !has_block && send.args.is_empty() => return self.type_specialize_ivar(block, send),
            VM_METHOD_TYPE_ATTRSET if !has_block && send.args.len() == 1 => return self.type_specialize_attrset(block, send),
            VM_METHOD_TYPE_OPTIMIZED if !has_block => self.type_specialize_optimized(block, send),
            VM_METHOD_TYPE_CFUNC if !unsafe { rb_zjit_method_tracing_currently_enabled() } => self.type_specialize_cfunc(block, send),
            _ => Err(SendNotOptimizedMethodType(MethodType::from(def_type))),
        }.map(|replacement| (block, replacement))
    }

    /// Specialize a Send to an ISEQ method into a SendDirect, and try to inline it.
    fn type_specialize_iseq(&mut self, mut block: BlockId, send: SendSpecialization) -> Result<(BlockId, InsnId), SendFallbackReason> {
        let SendSpecialization { insn_id, cd, ci, flags, mid, state, klass, lookup_cme, cme, caller_splat_length, .. } = send;
        // Check if we can optimize `foo(&block)` to a direct send: either `block` is
        // nil (strip it and send without a block) or `block` is monomorphically an
        // exact-class Proc (pass it through as the callee frame's specval).
        // `state` keeps referring to the pre-send frame state (block arg still on the
        // stack). Any guard that side-exits before the call re-executes the `send` in
        // the interpreter, so it must reconstruct the stack with the block arg present.
        // Only the direct-send frame setup uses `send_frame_state`, which has the nil
        // or Proc block arg stripped from the stack.
        let mut args = send.args.clone();
        let mut send_block = send.send_block;
        let mut has_block = send_block.is_some();
        let mut send_frame_state = state;
        let mut stripped_block_arg = false;
        let mut block_specval_arg = None;
        if send_block == Some(BlockHandler::BlockArg) {
            // The block arg is the last element in args
            if let Some(&block_arg) = args.last() {
                let original_argc = args.len();
                let statically_nil = self.is_a(block_arg, types::NilClass);
                let forward_block_specval = !statically_nil
                    && self.is_resolvable_block_param_proxy(block_arg, state)
                    && Self::can_forward_block_specval(cme, self.frame_state_iseq(state));
                let allowed_flags = if forward_block_specval {
                    VM_CALL_ARGS_BLOCKARG | VM_CALL_ARGS_SPLAT
                } else {
                    VM_CALL_ARGS_BLOCKARG
                };
                // Reject complex argument passing before emitting any block-arg guard;
                // a guard in front of a send that stays dynamic gates nothing.
                if unspecializable_call_type(flags & !allowed_flags) {
                    self.count_complex_call_features(block, insn_id, flags, state);
                    return Err(ComplexArgPass);
                }
                let block_arg_profiled_type = self.profiled_type_of_at(block_arg, state);
                let profiled_nil = block_arg_profiled_type.map_or(false, |pt| pt.is_nil());
                if forward_block_specval {
                    // Emitted by emit_block_specval() right before the call, after every check that may give up
                    block_specval_arg = Some(block_arg);
                    _ = args.pop();
                    send_block = None;
                    stripped_block_arg = true;
                    let new_state = self.frame_state(state).with_replaced_args(&args, original_argc);
                    send_frame_state = self.push_insn(block, Insn::Snapshot { state: Box::new(new_state) });
                } else if statically_nil || profiled_nil {
                    if !statically_nil {
                        // Guard needed when relying on profiled type. Uses the original
                        // `state` so a side exit re-executes the send with the block
                        // arg still on the VM stack.
                        //
                        // Recompile on exit so a site that starts seeing non-nil
                        // blocks re-profiles the block arg and drops this speculation
                        // (falling back to a dynamic send) instead of paying the guard
                        // side exit repeatedly. This matches the receiver GuardType
                        // below.
                        self.push_insn(block, Insn::GuardBitEquals {
                            val: block_arg,
                            expected: Const::Value(Qnil),
                            reason: Box::new(SideExitReason::BlockArgNotNil),
                            state,
                            recompile: Some(Recompile),
                        });
                    }
                    // Strip nil block arg and treat as no block
                    args = args[..args.len() - 1].to_vec();
                    send_block = None;
                    has_block = false;
                    stripped_block_arg = true;
                    // Frame state for the direct send only: the block arg is removed
                    // from the stack so the callee frame is laid out correctly.
                    let new_state = self.frame_state(state).with_replaced_args(&args, original_argc);
                    send_frame_state = self.push_insn(block, Insn::Snapshot { state: Box::new(new_state) });
                } else if block_arg_profiled_type.is_some_and(|pt| pt.is_proc()) {
                    // Guard the Proc and pass it through as the callee frame's
                    // specval.
                    let guarded = self.guard_type_recompile(
                        block, block_arg,
                        Type::from_profiled_type(block_arg_profiled_type.unwrap()),
                        state, Recompile,
                    );
                    _ = args.pop();
                    send_block = Some(BlockHandler::BlockArgProc(guarded));
                    stripped_block_arg = true;
                    let new_state = self.frame_state(state).with_replaced_args(&args, original_argc);
                    send_frame_state = self.push_insn(block, Insn::Snapshot { state: Box::new(new_state) });
                } else {
                    // Can't prove block arg is nil, a Proc, or the block param proxy
                    return Err(SendBlockArgNotNil);
                }
            }
        }

        // Mask out ARGS_BLOCKARG only if we've already handled the nil/Proc block arg case above.
        let mut flags_for_check = if stripped_block_arg { flags & !VM_CALL_ARGS_BLOCKARG } else { flags };
        // Caller splat specialization currently only supports ISEQ callees, so
        // skip the generic splat rejection here and validate its profile below.
        flags_for_check &= !VM_CALL_ARGS_SPLAT;
        if unspecializable_call_type(flags_for_check) {
            self.count_complex_call_features(block, insn_id, flags, state);
            return Err(ComplexArgPass);
        }

        // TODO(max): Allow non-iseq; cache cme
        // Only specialize positional-positional calls
        // TODO(max): Handle other kinds of parameter passing
        let iseq = unsafe { get_def_iseq_ptr((*cme).def) };
        let caller_args = CallerArguments::new(&args, ci);
        let caller_splat = if let Some(arg_idx) = caller_args.splat_arg_idx {
            // Count the profile shape for every caller-splat execution;
            // complex_arg_pass_caller_splat separately tracks fallbacks.
            self.count_caller_splat_profile(block, insn_id, state);
            // A Send without a caller-splat expansion selected by
            // `add_iseq_to_hir` stays dynamic.
            let Some(length) = caller_splat_length else {
                self.count_send(block, insn_id, Counter::complex_arg_pass_caller_splat);
                return Err(ComplexArgPass);
            };
            Some(CallerSplat {
                arg_idx,
                array: caller_args.original[arg_idx],
                length,
            })
        } else {
            None
        };
        let call = self.build_send_direct_args(&caller_args, caller_splat, iseq, has_block)
            .map_err(|failure| {
                failure.record(self, block, insn_id, SendDirectFallbackContext::Send);
                failure.reason
            })?;

        // Check singleton class assumption first, before emitting other patchpoints
        if !self.assume_no_singleton_classes(block, klass, state) {
            return Err(SingletonClassSeen);
        }

        if let Some(caller_splat) = caller_splat {
            self.emit_caller_splat(block, caller_splat, state);
            // Count caller-splat executions that take this optimized path.
            // This is a feature-specific counter, not part of optimized_send_count.
            self.count(block, Counter::caller_splat_optimized);
        }

        // Add PatchPoint for method redefinition
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });

        // Add GuardType for profiled receiver
        let recv = self.guard_send_receiver(block, &send);

        if let Some(block_arg) = block_specval_arg {
            let (join_block, specval) = self.emit_block_specval(block, block_arg, state);
            block = join_block;
            send_block = Some(BlockHandler::SpecVal(specval));
        }

        let SendDirectArgs { state: send_state, args: send_args, jit_entry_idx } =
            self.emit_send_direct_args(block, call, &args, send_frame_state, state);
        let replacement = self.try_inline_send_direct(block, Insn::SendDirect(Box::new(SendDirectData { recv, cd, cme, iseq, args: send_args, jit_entry_idx, state: send_state, exit_state: state, block: send_block })));
        Ok((block, replacement))
    }

    /// Specialize a Send to a method whose body is a block (`define_method`) into a SendDirect.
    fn type_specialize_bmethod(&mut self, block: BlockId, send: SendSpecialization) -> Result<InsnId, SendFallbackReason> {
        let SendSpecialization { insn_id, cd, ci, mid, state, klass, lookup_cme, cme, .. } = send;
        let procv = unsafe { rb_get_def_bmethod_proc((*cme).def) };
        let proc = unsafe { rb_jit_get_proc_ptr(procv) };
        let proc_block = unsafe { (*proc).block.as_ref() };
        // Target ISEQ bmethods. Can't handle for example, `define_method(:foo, &:foo)`
        // which makes a `block_type_symbol` bmethod.
        if proc_block.type_() != block_type_iseq {
            return Err(BmethodNonIseqProc);
        }
        let capture = unsafe { proc_block.as_.captured.as_ref() };
        let iseq = unsafe { *capture.code.iseq.as_ref() };

        let caller_args = CallerArguments::new(&send.args, ci);
        let call = self.build_send_direct_args(&caller_args, None, iseq, false)
            .map_err(|failure| {
                failure.record(self, block, insn_id, SendDirectFallbackContext::Send);
                failure.reason
            })?;

        // Patch points:
        // Check for "defined with an un-shareable Proc in a different Ractor"
        if !procv.shareable_p() && !self.assume_single_ractor_mode(block, state) {
            // TODO(alan): Turn this into a ractor belonging guard to work better in multi ractor mode.
            return Err(SingleRactorModeRequired);
        }
        // Check singleton class assumption first, before emitting other patchpoints
        if !self.assume_no_singleton_classes(block, klass, state) {
            return Err(SingletonClassSeen);
        }
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });

        let recv = self.guard_send_receiver(block, &send);

        let SendDirectArgs { state: send_state, args: send_args, jit_entry_idx } =
            self.emit_send_direct_args(block, call, &send.args, state, state);
        Ok(self.try_inline_send_direct(block, Insn::SendDirect(Box::new(SendDirectData { recv, cd, cme, iseq, args: send_args, jit_entry_idx, state: send_state, exit_state: state, block: None }))))
    }

    /// The profiled receiver shapes that an ivar accessor branches on (with a generic fallback)
    /// instead of guarding one shape: all of them when the receiver's class is known but several
    /// shapes were profiled for it, as in an arm of polymorphic dispatch, and the only one when
    /// we can't side-exit on a shape guard. Otherwise, there are none.
    fn send_dispatch_shapes(&self, recv: InsnId, send: &SendSpecialization) -> Vec<ProfiledType> {
        // The shape is only meaningful for (and loadable from) a heap object.
        if !self.is_a(recv, types::HeapBasicObject) {
            return vec![];
        }
        let buckets = match send.profiled_type {
            Some(profiled_type) if self.policy.no_side_exits => vec![profiled_type],
            Some(_) => vec![],
            None => {
                let Some(profiles) = self.profiles.as_ref() else { return vec![]; };
                let summary = self.profile_summary(profiles, send.recv, send.state);
                if !summary.is_polymorphic() {
                    return vec![];
                }
                summary.buckets().to_vec()
            }
        };
        // The shapes describe the ivar layout of `klass` objects only.
        if buckets.iter().any(|profiled_type| profiled_type.flags().is_immediate() || profiled_type.class() != send.klass) {
            return vec![];
        }
        let mut shapes: Vec<ProfiledType> = Vec::with_capacity(buckets.len());
        for profiled_type in buckets {
            if !shapes.iter().any(|seen| seen.shape() == profiled_type.shape()) {
                shapes.push(profiled_type);
            }
        }
        shapes
    }

    /// Branch on the shape of `recv`, running the code `emit_arm` emits for the first of `arms`
    /// with that shape, or else the code `emit_fallback` emits. Both return the result value.
    /// Returns the block where the branches join and the result.
    fn emit_shape_dispatch<T: Copy>(
        &mut self,
        mut block: BlockId,
        recv: InsnId,
        arms: &[(ShapeId, T)],
        state: InsnId,
        result_type: Type,
        emit_arm: impl Fn(&mut Self, BlockId, T) -> InsnId,
        emit_fallback: impl FnOnce(&mut Self, BlockId) -> InsnId,
    ) -> (BlockId, InsnId) {
        let insn_idx = u32::try_from(self.frame_state_insn_idx(state)).unwrap();
        let join_block = self.new_block(insn_idx);
        let actual_shape = self.load_shape(block, recv);
        for &(shape, arm) in arms {
            let expected_shape = self.push_insn(block, Insn::Const { val: Const::CShape(shape) });
            let has_shape = self.push_insn(block, Insn::IsBitEqual { left: actual_shape, right: expected_shape });
            let arm_block = self.new_block(insn_idx);
            let fall_through = self.new_block(insn_idx);
            self.push_insn(block, Insn::CondBranch {
                val: has_shape,
                if_true: BranchEdge { target: arm_block, args: vec![] },
                if_false: BranchEdge { target: fall_through, args: vec![] },
            });
            let result = emit_arm(self, arm_block, arm);
            self.push_insn(arm_block, Insn::Jump(BranchEdge { target: join_block, args: vec![result] }));
            block = fall_through;
        }
        let result = emit_fallback(self, block);
        self.push_insn(block, Insn::Jump(BranchEdge { target: join_block, args: vec![result] }));
        let join_param = self.push_insn(join_block, Insn::Param);
        self.insn_types[join_param] = result_type;
        (join_block, join_param)
    }

    /// Specialize a Send to an `attr_reader` method into an ivar read.
    fn type_specialize_ivar(&mut self, block: BlockId, send: SendSpecialization) -> Result<(BlockId, InsnId), SendFallbackReason> {
        let SendSpecialization { mid, state, klass, lookup_cme, cme, .. } = send;
        // Check singleton class assumption first, before emitting other patchpoints
        if !self.assume_no_singleton_classes(block, klass, state) {
            return Err(SingletonClassSeen);
        }

        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });

        let id = unsafe { get_cme_def_body_attr_id(cme) };
        let recv = self.guard_send_receiver(block, &send);
        // With several profiled shapes, or when we can't side-exit on a shape guard, branch on
        // the shapes we can load the ivar from and read it generically for any other shape.
        let mut arms = vec![];
        for profiled_type in self.send_dispatch_shapes(recv, &send) {
            let shape = profiled_type.shape();
            assert!(shape.is_valid());
            // too-complex shapes can't use index access
            if !shape.is_complex() && self.assume_ivar_read_ractor_independent(block, shape, state) {
                arms.push((shape, profiled_type));
            }
        }
        if !arms.is_empty() {
            return Ok(self.emit_shape_dispatch(block, recv, &arms, state, types::BasicObject,
                |fun, arm_block, profiled_type| fun.load_ivar(arm_block, recv, profiled_type, id),
                |fun, fallback_block| fun.push_insn(fallback_block, Insn::GetIvar { self_val: recv, id, ic: std::ptr::null(), state }),
            ));
        }
        let replacement = if let Some(profiled_type) = send.profiled_type {
            self.try_emit_optimized_getivar(block, recv, id, profiled_type, state).unwrap_or_else(|counter| {
                self.count(block, counter);
                self.push_insn(block, Insn::GetIvar { self_val: recv, id, ic: std::ptr::null(), state })
            })
        } else {
            // No shape information, just static class information
            let resolution = self.resolve_receiver_type_from_profile(recv, state);
            let counter = Self::getivar_fallback_reason(resolution, std::ptr::null());
            self.count(block, counter);
            self.push_insn(block, Insn::GetIvar { self_val: recv, id, ic: std::ptr::null(), state })
        };
        Ok((block, replacement))
    }

    /// Specialize a Send to an `attr_writer` method into an ivar write.
    fn type_specialize_attrset(&mut self, block: BlockId, send: SendSpecialization) -> Result<(BlockId, InsnId), SendFallbackReason> {
        let SendSpecialization { insn_id, flags, mid, state, klass, lookup_cme, cme, .. } = send;
        let val = send.args[0];
        // With a keyword argument, the operand is the keyword's value, but the
        // method has to receive a Hash of the keywords.
        if flags & VM_CALL_KWARG != 0 {
            self.count_complex_call_features(block, insn_id, flags, state);
            return Err(ComplexArgPass);
        }
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });
        let id = unsafe { get_cme_def_body_attr_id(cme) };
        let recv = self.guard_send_receiver(block, &send);
        // With several profiled shapes, or when we can't side-exit on a shape guard, branch on
        // the shapes we can store the ivar to and write it generically for any other shape.
        let mut arms = vec![];
        for profiled_type in self.send_dispatch_shapes(recv, &send) {
            if let Ok(spec) = self.prepare_optimized_setivar(id, profiled_type) {
                arms.push((profiled_type.shape(), spec));
            }
        }
        if !arms.is_empty() {
            let (join_block, _) = self.emit_shape_dispatch(block, recv, &arms, state, self.type_of(val),
                |fun, arm_block, spec| { fun.emit_optimized_setivar(arm_block, recv, id, val, spec); val },
                |fun, fallback_block| { fun.push_insn(fallback_block, Insn::SetIvar { self_val: recv, id, ic: std::ptr::null(), val, state }); val },
            );
            return Ok((join_block, val));
        }
        if let Some(profiled_type) = send.profiled_type {
            self.try_emit_optimized_setivar(block, recv, id, val, profiled_type, state, Some(Recompile)).unwrap_or_else(|counter| {
                self.count(block, counter);
                self.push_insn(block, Insn::SetIvar { self_val: recv, id, ic: std::ptr::null(), val, state });
            });
        } else {
            // No shape information, just static class information
            self.push_insn(block, Insn::SetIvar { self_val: recv, id, ic: std::ptr::null(), val, state });
        }
        Ok((block, val))
    }

    /// Specialize a Send to an optimized method (Proc#call, Struct accessors).
    fn type_specialize_optimized(&mut self, block: BlockId, send: SendSpecialization) -> Result<InsnId, SendFallbackReason> {
        let SendSpecialization { insn_id, recv, flags, mid, state, klass, lookup_cme, cme, .. } = send;
        let opt_type: OptimizedMethodType = unsafe { get_cme_def_body_optimized_type(cme) }.into();
        match (opt_type, send.args.as_slice()) {
            (OptimizedMethodType::Call, _) => {
                // rb_optimized_call doesn't drop a nil or empty keyword splat or convert it
                // to a Hash as the interpreter does, so keyword splats take the generic send.
                if flags & (VM_CALL_ARGS_SPLAT | VM_CALL_KWARG | VM_CALL_KW_SPLAT) != 0 {
                    self.count_complex_call_features(block, insn_id, flags, state);
                    return Err(ComplexArgPass);
                }
                // Check singleton class assumption first, before emitting other patchpoints
                if !self.assume_no_singleton_classes(block, klass, state) {
                    return Err(SingletonClassSeen);
                }
                self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });
                let recv = self.guard_send_receiver(block, &send);
                Ok(self.push_insn(block, Insn::InvokeProc { recv, args: send.args.clone(), state }))
            }
            (OptimizedMethodType::StructAref, &[]) | (OptimizedMethodType::StructAset, &[_]) => {
                // A keyword argument is passed to the setter as a Hash, as for attr_writer
                if unspecializable_call_type(flags) || flags & VM_CALL_KWARG != 0 {
                    self.count_complex_call_features(block, insn_id, flags, state);
                    return Err(ComplexArgPass);
                }
                let index: i32 = unsafe { get_cme_def_body_optimized_index(cme) }
                                .try_into()
                                .unwrap();
                // We are going to use an encoding that takes a 4-byte immediate which
                // limits the offset to INT32_MAX.
                {
                    let native_index = (index as i64) * (SIZEOF_VALUE as i64);
                    if native_index > (i32::MAX as i64) {
                        return Err(OperandTooLarge);
                    }
                }
                // Get the profiled type to check if the fields is embedded or heap allocated.
                let Some(is_embedded) = self.profiled_type_of_at(recv, state).map(|t| t.flags().is_struct_embedded()) else {
                    // No (monomorphic/skewed polymorphic) profile info
                    return Err(SendNoProfiles);
                };
                // Check singleton class assumption first, before emitting other patchpoints
                if !self.assume_no_singleton_classes(block, klass, state) {
                    return Err(SingletonClassSeen);
                }
                self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass, method: mid, cme: lookup_cme }, state });
                let recv = self.guard_send_receiver(block, &send);
                // All structs from the same Struct class should have the same
                // length. So if our recv is embedded all runtime
                // structs of the same class should be as well, and the same is
                // true of the converse.
                //
                // No need for a GuardShape.
                if let OptimizedMethodType::StructAset = opt_type {
                    self.guard_not_frozen(block, recv, state);
                }

                let (target, offset) = if is_embedded {
                    let offset = RUBY_OFFSET_RSTRUCT_AS_ARY + (SIZEOF_VALUE_I32 * index);
                    (recv, offset)
                } else {
                    let as_heap = self.load_field(block, recv, FieldName::as_heap, RUBY_OFFSET_RSTRUCT_AS_HEAP_PTR, types::CPtr);
                    let offset = SIZEOF_VALUE_I32 * index;
                    (as_heap, offset)
                };

                if let (OptimizedMethodType::StructAset, &[val]) = (opt_type, send.args.as_slice()) {
                    self.push_insn(block, Insn::StoreField { recv: target, id: mid.into(), offset, val, num_bits: types::BasicObject.num_bits() });
                    self.write_barrier(block, recv, val);
                    Ok(val)
                } else { // StructAref
                    Ok(self.load_field(block, target, mid.into(), offset, types::BasicObject))
                }
            },
            _ => Err(SendNotOptimizedMethodTypeOptimized(opt_type)),
        }
    }

    /// Specialize a Send to a C method into an inlined replacement, a CCall, or a C call with a
    /// frame.
    fn type_specialize_cfunc(&mut self, block: BlockId, send: SendSpecialization) -> Result<InsnId, SendFallbackReason> {
        let SendSpecialization { insn_id: send_insn_id, cd, ci: call_info, state, klass: recv_class, lookup_cme, cme, .. } = send;
        let args = send.args.clone();
        let argc = unsafe { vm_ci_argc(call_info) };
        let method_id = unsafe { rb_vm_ci_mid(call_info) };

        let ci_flags = unsafe { vm_ci_flag(call_info) };
        // When seeing &block argument, fall back to dynamic dispatch for now
        // TODO: Support block forwarding
        if unspecializable_c_call_type(ci_flags) {
            // Only count features NOT already counted in type_specialize.
            if !unspecializable_call_type(ci_flags) {
                self.count_complex_call_features(block, send_insn_id, ci_flags, state);
            }
            return Err(ComplexArgPass);
        }

        let blockiseq = match send.send_block {
            Some(BlockHandler::BlockArg) => unreachable!("unsupported &block should have been filtered out"),
            Some(BlockHandler::BlockArgProc(_) | BlockHandler::SpecVal(_)) => unreachable!("BlockArgProc and SpecVal are only built for ISEQ callees"),
            Some(BlockHandler::BlockIseq(blockiseq)) => Some(blockiseq),
            None => None,
        };

        let cfunc = unsafe { get_cme_def_body_cfunc(cme) };
        // Find the `argc` (arity) of the C method, which describes the parameters it expects
        let cfunc_argc = unsafe { get_mct_argc(cfunc) };
        let cfunc_ptr = unsafe { get_mct_func(cfunc) }.cast();
        let name = unsafe { (*cme).called_id };

        // Look up annotations
        let props = ZJITState::get_method_annotations().get_cfunc_properties(cme);
        if props.is_none() && get_option!(stats) {
            self.count_not_annotated_cfunc(block, send_insn_id, cme);
        }
        let props = props.unwrap_or_default();
        let return_type = props.return_type;
        let elidable = match blockiseq {
            Some(_) => false, // Don't consider cfuncs with block arguments as elidable for now
            None => props.elidable,
        };

        match cfunc_argc {
            0.. => {
                // (self, arg0, arg1, ..., argc) form
                //
                // Bail on argc mismatch
                if argc != cfunc_argc as u32 {
                    return Err(ArgcParamMismatch);
                }

                // Check singleton class assumption first, before emitting other patchpoints
                if !self.assume_no_singleton_classes(block, recv_class, state) {
                    return Err(SingletonClassSeen);
                }

                // Commit to the replacement. Put PatchPoint.
                self.gen_patch_points_for_optimized_ccall(block, recv_class, method_id, lookup_cme, state);

                // Guard receiver class
                let recv = self.guard_send_receiver(block, &send);

                // Try inlining the cfunc into HIR. Only inline if we don't have a block argument
                if blockiseq.is_none() {
                    if let Some(replacement) = self.try_inline_cfunc(block, &props, recv, &args, state) {
                        return Ok(replacement);
                    }

                    // Only allow leaf calls if we don't have a block argument
                    if props.leaf && props.no_gc {
                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                        let owner = unsafe { (*cme).owner };
                        let ccall = self.push_insn(block, Insn::CCall { cfunc: cfunc_ptr, recv, args, name, owner, return_type, elidable });
                        self.insn_types[ccall] = self.infer_type(ccall);
                        return Ok(ccall);
                    }
                }

                // Emit a call
                if get_option!(stats) {
                    self.count_not_inlined_cfunc(block, cme);
                }
                let ccall = self.push_insn(block, Insn::CCallWithFrame(Box::new(CCallWithFrameData {
                    cd,
                    cfunc: cfunc_ptr,
                    recv,
                    args,
                    cme,
                    name,
                    state,
                    return_type,
                    elidable,
                    block: blockiseq.map(BlockHandler::BlockIseq),
                })));
                self.insn_types[ccall] = self.infer_type(ccall);
                Ok(ccall)
            }
            // Variadic method
            -1 => {
                // The method gets a pointer to the first argument
                // func(int argc, VALUE *argv, VALUE recv)

                // Check singleton class assumption first, before emitting other patchpoints
                if !self.assume_no_singleton_classes(block, recv_class, state) {
                    return Err(SingletonClassSeen);
                }

                self.gen_patch_points_for_optimized_ccall(block, recv_class, method_id, lookup_cme, state);

                // Guard receiver class
                let recv = self.guard_send_receiver(block, &send);

                // Try inlining the cfunc into HIR. Only inline if we don't have a block argument
                if blockiseq.is_none() {
                    if let Some(replacement) = self.try_inline_cfunc(block, &props, recv, &args, state) {
                        return Ok(replacement);
                    }

                    // Only allow inline calls if they are leaf, don't allocate, and don't have a block argument
                    if props.leaf && props.no_gc {
                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                        let owner = unsafe { (*cme).owner };
                        let ccall = self.push_insn(block, Insn::CCall { cfunc: cfunc_ptr, recv, args, name, owner, return_type, elidable });
                        self.insn_types[ccall] = self.infer_type(ccall);
                        return Ok(ccall);
                    }
                }

                // No inlining; emit a call
                if get_option!(stats) {
                    self.count_not_inlined_cfunc(block, cme);
                }

                let ccall = self.push_insn(block, Insn::CCallVariadic(Box::new(CCallVariadicData {
                    cfunc: cfunc_ptr,
                    recv,
                    args,
                    cme,
                    name: method_id,
                    state,
                    return_type,
                    elidable,
                    block: blockiseq.map(BlockHandler::BlockIseq),
                })));
                self.insn_types[ccall] = self.infer_type(ccall);
                Ok(ccall)
            }
            -2 => {
                // (self, args_ruby_array)
                Err(SendCfuncArrayVariadic)
            }
            _ => unreachable!("unknown cfunc kind: argc={argc}")
        }
    }

    /// If we have an HIR intrinsic registered for this C method, emit the HIR
    /// into `block` and return the replacement value. Otherwise, return None
    /// and leave `block` unchanged.
    fn infer_type_if_any(&mut self, insn: InsnId) {
        if !self.insns[insn].has_output() {
            return;
        }
        if self.type_of(insn).bit_equal(types::Any) {
            self.insn_types[insn] = self.infer_type(insn);
        }
    }

    fn try_inline_cfunc(&mut self, block: BlockId, props: &crate::cruby_methods::FnProperties, recv: InsnId, args: &[InsnId], state: InsnId) -> Option<InsnId> {
        let tmp_block = self.new_block(u32::MAX);
        let Some(replacement) = (props.inline)(self, tmp_block, recv, args, state) else {
            self.remove_block(tmp_block);
            return None;
        };
        // Copy contents of tmp_block to block
        assert_ne!(block, tmp_block);
        let insns = std::mem::take(&mut self.blocks[tmp_block].insns);
        for &insn in &insns {
            self.infer_type_if_any(insn);
        }
        self.blocks[block].insns.extend(insns);
        self.count(block, Counter::inline_cfunc_optimized_send_count);
        self.infer_type_if_any(replacement);
        self.remove_block(tmp_block);
        Some(replacement)
    }

    /// Rewrite eligible Send opcodes into SendDirect
    /// opcodes if we know the target ISEQ statically. This removes run-time method lookups and
    /// opens the door for inlining.
    /// Also try and inline constant caches, specialize object allocations, and more.
    fn type_specialize(&mut self) {
        let send_counters = std::mem::take(&mut self.send_counters);
        self.type_specialize_blocks(self.reverse_post_order(), &send_counters, |_, _| true);
        crate::stats::trace_compile_phase("infer_types", || self.infer_types());
    }

    /// Specialize the instructions in `blocks` that `filter` accepts. See [`Function::type_specialize`].
    fn type_specialize_blocks(&mut self, blocks: Vec<BlockId>, send_counters: &HashMap<InsnId, InsnId>, filter: impl Fn(&Self, &Insn) -> bool) {
        for mut block in blocks {
            let old_insns = std::mem::take(&mut self.blocks[block].insns);
            assert!(self.blocks[block].insns.is_empty());
            for insn_id in old_insns {
                // Retry dynamic sends without accumulating counters from previous attempts.
                // Keep counters for successful replacements, even if an inlined call's
                // return value resolves to another dynamic send.
                if send_counters.get(&insn_id).is_some_and(|&send|
                    self.find_id(send) == send && self.insns[send].is_send()
                ) {
                    continue;
                }
                let resolved = self.resolve(insn_id);
                if !filter(self, resolved.insn(self)) {
                    self.push_insn_id(block, insn_id);
                    continue;
                }
                match resolved.insn(self) {
                    &Insn::Send { recv, state, reason, .. } => {
                        let (klass, profiled_type) = match self.resolve_receiver_type(recv, self.type_of(recv), state) {
                            ReceiverTypeResolution::StaticallyKnown { class } => (class, None),
                            ReceiverTypeResolution::Monomorphic { profiled_type }
                            | ReceiverTypeResolution::SkewedPolymorphic { profiled_type } => {
                                // A polymorphic fallback only sees receivers that its dispatch arms
                                // don't take, so a guard for the profiled type there would always fail.
                                if reason == SendPolymorphicFallback {
                                    self.push_insn_id(block, insn_id);
                                    continue;
                                }
                                (profiled_type.class(), Some(profiled_type))
                            }
                            ReceiverTypeResolution::SkewedMegamorphic { .. }
                            | ReceiverTypeResolution::Megamorphic => {
                                self.set_dynamic_send_reason(insn_id, SendMegamorphic);
                                self.push_insn_id(block, insn_id);
                                continue;
                            }
                            ReceiverTypeResolution::Polymorphic => {
                                self.set_dynamic_send_reason(insn_id, SendPolymorphic);
                                self.push_insn_id(block, insn_id);
                                continue;
                            }
                            ReceiverTypeResolution::NoProfile => {
                                self.set_dynamic_send_reason(insn_id, SendNoProfiles);
                                self.push_insn_id(block, insn_id);
                                continue;
                            }
                        };
                        match self.type_specialize_send(block, insn_id, klass, profiled_type) {
                            Ok((next_block, replacement)) => {
                                block = next_block;
                                self.make_equal_to(insn_id, replacement);
                            }
                            Err(reason) => {
                                self.set_dynamic_send_reason(insn_id, reason);
                                self.push_insn_id(block, insn_id);
                            }
                        }
                    }
                    &Insn::IsMethodCfunc { val, cd, cfunc, state } if self.type_of(val).ruby_object_known() => {
                        let class = self.type_of(val).ruby_object().unwrap();
                        let cd_owner = self.frame_state_iseq(state);
                        let cme = unsafe { rb_zjit_vm_search_method(cd_owner.into(), cd as *mut rb_call_data, class) };
                        let is_expected_cfunc = unsafe { rb_zjit_cme_is_cfunc(cme, cfunc as *const c_void) };
                        let method = unsafe { rb_vm_ci_mid((*cd).ci) };
                        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass: class, method, cme }, state });
                        let replacement = self.push_insn(block, Insn::Const { val: Const::CBool(is_expected_cfunc) });
                        self.insn_types[replacement] = self.infer_type(replacement);
                        self.make_equal_to(insn_id, replacement);
                    }
                    &Insn::ObjectAlloc { val, state } => {
                        if let Some(replacement) = self.try_inline_object_alloc(block, val, state) {
                            self.insn_types[replacement] = self.infer_type(replacement);
                            self.make_equal_to(insn_id, replacement);
                        } else {
                            self.push_insn_id(block, insn_id);
                        }
                    }
                    &Insn::NewRange { low, high, flag, state } => {
                        // range_init skips the `<=>` check when both low and high are Fixnum or nil
                        let fixnum_or_nil = |fun: &Self, val: InsnId| {
                            if fun.likely_a(val, types::Fixnum, state) {
                                Some(types::Fixnum)
                            } else if fun.likely_a(val, types::NilClass, state) {
                                Some(types::NilClass)
                            } else {
                                None
                            }
                        };
                        if let (Some(low_type), Some(high_type)) = (fixnum_or_nil(self, low), fixnum_or_nil(self, high)) {
                            let low_fix = self.coerce_to(block, low, low_type, state);
                            let high_fix = self.coerce_to(block, high, high_type, state);
                            let replacement = self.push_insn(block, Insn::NewRangeFixnum { low: low_fix, high: high_fix, flag, state });
                            self.make_equal_to(insn_id, replacement);
                            self.insn_types[replacement] = self.infer_type(replacement);
                        } else {
                            self.push_insn_id(block, insn_id);
                        };
                    }
                    &Insn::InvokeSuper { recv, cd, blockiseq, state, .. } => {
                        // Restatement of method_entry_iseqptr().
                        fn method_entry_iseqptr(me: *const rb_callable_method_entry_t) -> IseqPtr {
                            if unsafe { get_cme_def_type(me) } == VM_METHOD_TYPE_ISEQ {
                                unsafe { get_def_iseq_ptr((*me).def) }
                            } else {
                                std::ptr::null()
                            }
                        }

                        // Restatement of vm_super_check_self(), returning the class that `self`
                        // must be an instance of to run `super_cme`, if any. A method from a
                        // class assumes `self` is an instance of the class. For methods from a
                        // module, accept what UnboundMethod#bind accepts: any object, except that
                        // a method from a refinement of a class needs an instance of the refined
                        // class.
                        fn super_check_self_class(super_cme: *const rb_callable_method_entry_t) -> Option<VALUE> {
                            // A refined method entry is not yet a concrete call destination.
                            // We don't specialize calls to those, and rb_vm_invokesuper()
                            // checks once it is resolved.
                            if unsafe { get_cme_def_type(super_cme) } == VM_METHOD_TYPE_REFINED {
                                return None;
                            }
                            let mut owner = unsafe { (*super_cme).owner };
                            if owner.builtin_type() == RUBY_T_MODULE && owner.builtin_flags() & RMODULE_IS_REFINEMENT.to_usize() != 0 {
                                owner = unsafe { rb_refinement_module_get_refined_class(owner) };
                            }
                            if !owner.special_const_p() && owner.builtin_type() == RUBY_T_CLASS {
                                Some(owner)
                            } else {
                                None
                            }
                        }

                        // Helper to emit common guards for super call optimization.
                        fn emit_super_call_guards(
                            fun: &mut Function,
                            block: BlockId,
                            super_cme: *const rb_callable_method_entry_t,
                            current_cme: *const rb_callable_method_entry_t,
                            mid: ID,
                            state: InsnId,
                            local_iseq: IseqPtr,
                            recv: InsnId,
                            self_check_classes: [Option<VALUE>; 2],
                        ) {
                            fun.push_insn(block, Insn::PatchPoint {
                                invariant: Invariant::MethodRedefined {
                                    klass: unsafe { (*super_cme).defined_class },
                                    method: mid,
                                    cme: super_cme
                                },
                                state
                            });

                            // Get the EP of the ISeq of the containing method, or "local level", skipping over block-level EPs.
                            // Equivalent of GET_LEP() macro. The iseq is the FrameState's, not the
                            // outer compilation's, so that an inlined super call walks from the
                            // callee's CFP rather than the caller's.
                            let level = get_lvar_level(local_iseq);
                            let lep = fun.get_ep(block, level);
                            let method_entry = fun.load_ep_env_field(block, lep, EnvField::MeCref, types::RubyValue);
                            // Guard that it matches the expected CME
                            fun.push_insn(block, Insn::GuardBitEquals { val: method_entry, expected: Const::Value(current_cme.into()), reason: Box::new(SideExitReason::GuardSuperMethodEntry), state, recompile: None });

                            // The is-a checks on `self` from vm_search_super_method(). The
                            // interpreter raises on failure. These fold away when the type of
                            // `self` already satisfies the check.
                            for klass in self_check_classes.into_iter().flatten() {
                                let class = fun.push_insn(block, Insn::Const { val: Const::Value(klass) });
                                let is_a = fun.push_insn(block, Insn::IsA { val: recv, class });
                                fun.push_insn(block, Insn::GuardType { val: is_a, guard_type: types::TrueClass, state, recompile: None });
                            }

                            let block_handler = fun.load_ep_env_field(block, lep, EnvField::Specval, types::RubyValue);
                            fun.push_insn(block, Insn::GuardBitEquals {
                                val: block_handler,
                                expected: Const::Value(VALUE(VM_BLOCK_HANDLER_NONE as usize)),
                                reason: Box::new(SideExitReason::UnhandledBlockArg),
                                state,
                                recompile: Some(Recompile),
                            });
                        }

                        // Don't handle calls with literal blocks (e.g., super { ... })
                        if !blockiseq.is_null() {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperCallWithBlock);
                            continue;
                        }

                        let (frame_state_iseq, frame_state_insn_idx) = {
                            let frame_state = self.frame_state_ref(state);
                            (frame_state.iseq, frame_state.insn_idx)
                        };

                        // Don't handle super in a block since that needs a loop to find the running CME.
                        if frame_state_iseq != unsafe { rb_get_iseq_body_local_iseq(frame_state_iseq) } {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperFromBlock);
                            continue;
                        }

                        let ci = unsafe { (*cd).ci };
                        let flags = unsafe { rb_vm_ci_flag(ci) };
                        assert!(flags & VM_CALL_FCALL != 0);

                        // Reject calls with complex argument handling.
                        if unspecializable_c_call_type(flags) {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperComplexArgsPass);
                            continue;
                        }

                        // Get the profiled CME from the current method.
                        if self.profiles.is_none() {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperNoProfiles);
                            continue;
                        }

                        // Use frame_state_iseq so that an inlined super call looks up its
                        // profiled CME against the callee's payload rather than the outer
                        // compilation's. The runtime guard walks from the live CFP, which is
                        // the callee's CFP for inlined code, so the profile lookup must agree.
                        let local_payload = get_or_create_iseq_payload(frame_state_iseq);
                        let Some(current_cme) = local_payload.profile.get_super_method_entry(frame_state_insn_idx) else {
                            self.push_insn_id(block, insn_id);

                            // The absence of the super CME could be due to a missing profile, but
                            // if we've made it this far the value would have been deleted, indicating
                            // that the call is at least polymorphic and possibly megamorphic.
                            self.set_dynamic_send_reason(insn_id, SuperPolymorphic);
                            continue;
                        };

                        if local_payload.profile.super_saw_block(frame_state_insn_idx) {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperCallWithBlock);
                            continue;
                        }

                        // Get defined_class and method ID from the profiled CME.
                        let current_defined_class = unsafe { (*current_cme).defined_class };
                        let mid = unsafe { get_def_original_id((*current_cme).def) };

                        // The check before the search in vm_search_super_method(): outside the
                        // body of a method from a class, `self` could be anything, so is-a
                        // check it against the class.
                        let defined_class_type = current_defined_class.builtin_type();
                        let pre_search_check_class = if defined_class_type == RUBY_T_CLASS
                            && frame_state_iseq != method_entry_iseqptr(current_cme)
                        {
                            Some(current_defined_class)
                        } else {
                            None
                        };

                        // The superclass of a refinement's iclass can be another refinement activated by the caller.
                        if unsafe { rb_zjit_iclass_for_refinement_p(current_defined_class) } {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperFromRefinement);
                            continue;
                        }

                        // Compute superclass: RCLASS_SUPER(RCLASS_ORIGIN(defined_class))
                        let superclass = unsafe { rb_class_get_superclass(RCLASS_ORIGIN(current_defined_class)) };
                        // RCLASS_SUPER() is 0 for BasicObject.
                        if !superclass.test() {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperClassNotFound);
                            continue;
                        }

                        // Look up the super method.
                        let mut super_cme = unsafe { rb_callable_method_entry(superclass, mid) };
                        if super_cme.is_null() {
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperTargetNotFound);
                            continue;
                        }

                        // As with Send, depend on the lookup entry rather than its alias target.
                        let lookup_cme = super_cme;
                        let mut def_type = unsafe { get_cme_def_type(super_cme) };
                        while def_type == VM_METHOD_TYPE_ALIAS {
                            super_cme = unsafe { rb_aliased_callable_method_entry(super_cme) };
                            def_type = unsafe { get_cme_def_type(super_cme) };
                        }

                        // The check after the search in vm_search_super_method(): when `super`
                        // from a module, is-a check `self` based on where the `super` lands.
                        let landing_check_class = if defined_class_type == RUBY_T_ICLASS {
                            super_check_self_class(lookup_cme)
                        } else {
                            None
                        };
                        let self_check_classes = [pre_search_check_class, landing_check_class];

                        let args = match resolved.insn(self) {
                            Insn::InvokeSuper { args, .. } => args.to_vec(),
                            _ => unreachable!("expected InvokeSuper insn"),
                        };

                        if def_type == VM_METHOD_TYPE_ISEQ {
                            // Check if the super method's parameters support direct send.
                            // If not, we can't do direct dispatch.
                            let super_iseq = unsafe { get_def_iseq_ptr((*super_cme).def) };
                            // TODO: pass Option<blockiseq> to build_send_direct_args when we start specializing `super { ... }`.
                            let caller_args = CallerArguments::new(&args, ci);
                            let Ok(call) = self.build_send_direct_args(&caller_args, None, super_iseq, false)
                                .inspect_err(|failure| failure.record(self, block, insn_id, SendDirectFallbackContext::Super)) else {
                                self.push_insn_id(block, insn_id); continue;
                            };

                            emit_super_call_guards(self, block, lookup_cme, current_cme, mid, state, frame_state_iseq, recv, self_check_classes);

                            let SendDirectArgs { state: send_state, args: send_args, jit_entry_idx } =
                                self.emit_send_direct_args(block, call, &args, state, state);
                            // Use SendDirect with the super method's CME and ISEQ.
                            let replacement = self.try_inline_send_direct(block, Insn::SendDirect(Box::new(SendDirectData {
                                recv,
                                cd,
                                cme: super_cme,
                                iseq: super_iseq,
                                args: send_args,
                                jit_entry_idx,
                                state: send_state,
                                exit_state: state,
                                block: None,
                            })));
                            self.make_equal_to(insn_id, replacement);

                        } else if def_type == VM_METHOD_TYPE_CFUNC {
                            let cfunc = unsafe { get_cme_def_body_cfunc(super_cme) };
                            let cfunc_argc = unsafe { get_mct_argc(cfunc) };
                            let cfunc_ptr = unsafe { get_mct_func(cfunc) }.cast();

                            let props = ZJITState::get_method_annotations().get_cfunc_properties(super_cme);
                            if props.is_none() && get_option!(stats) {
                                self.count_not_annotated_cfunc(block, insn_id, super_cme);
                            }
                            let props = props.unwrap_or_default();

                            match cfunc_argc {
                                // C function with fixed argument count.
                                0.. => {
                                    // Check argc matches
                                    if args.len() != cfunc_argc as usize {
                                        self.push_insn_id(block, insn_id);
                                        self.set_dynamic_send_reason(insn_id, ArgcParamMismatch);
                                        continue;
                                    }
                                    emit_super_call_guards(self, block, lookup_cme, current_cme, mid, state, frame_state_iseq, recv, self_check_classes);

                                    // Try inlining the cfunc into HIR
                                    let tmp_block = self.new_block(u32::MAX);
                                    if let Some(replacement) = (props.inline)(self, tmp_block, recv, &args, state) {
                                        // Copy contents of tmp_block to block
                                        assert_ne!(block, tmp_block);
                                        let insns = std::mem::take(&mut self.blocks[tmp_block].insns);
                                        self.blocks[block].insns.extend(insns);
                                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                                        self.make_equal_to(insn_id, replacement);
                                        if self.type_of(replacement).bit_equal(types::Any) {
                                            // Not set yet; infer type
                                            self.insn_types[replacement] = self.infer_type(replacement);
                                        }
                                        self.remove_block(tmp_block);
                                        continue;
                                    }

                                    // Use CCallWithFrame for the C function.
                                    let name = unsafe { (*super_cme).called_id };
                                    let owner = unsafe { (*super_cme).owner };
                                    let return_type = props.return_type;
                                    let elidable = props.elidable;
                                    // Filter for a leaf and GC free function
                                    let ccall = if props.leaf && props.no_gc {
                                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                                        self.push_insn(block, Insn::CCall { cfunc: cfunc_ptr, recv, args, name, owner, return_type, elidable })
                                    } else {
                                        if get_option!(stats) {
                                            self.count_not_inlined_cfunc(block, super_cme);
                                        }
                                        self.push_insn(block, Insn::CCallWithFrame(Box::new(CCallWithFrameData {
                                            cd,
                                            cfunc: cfunc_ptr,
                                            recv,
                                            args,
                                            cme: super_cme,
                                            name,
                                            state,
                                            return_type,
                                            elidable,
                                            block: None,
                                        })))
                                    };
                                    self.make_equal_to(insn_id, ccall);
                                }

                                // Variadic C function: func(int argc, VALUE *argv, VALUE recv)
                                -1 => {
                                    emit_super_call_guards(self, block, lookup_cme, current_cme, mid, state, frame_state_iseq, recv, self_check_classes);

                                    // Try inlining the cfunc into HIR
                                    let tmp_block = self.new_block(u32::MAX);
                                    if let Some(replacement) = (props.inline)(self, tmp_block, recv, &args, state) {
                                        // Copy contents of tmp_block to block
                                        assert_ne!(block, tmp_block);
                                        let insns = std::mem::take(&mut self.blocks[tmp_block].insns);
                                        self.blocks[block].insns.extend(insns);
                                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                                        self.make_equal_to(insn_id, replacement);
                                        if self.type_of(replacement).bit_equal(types::Any) {
                                            // Not set yet; infer type
                                            self.insn_types[replacement] = self.infer_type(replacement);
                                        }
                                        self.remove_block(tmp_block);
                                        continue;
                                    }

                                    // Use CCallVariadic for the variadic C function.
                                    let name = unsafe { (*super_cme).called_id };
                                    let owner = unsafe { (*super_cme).owner };
                                    let return_type = props.return_type;
                                    let elidable = props.elidable;
                                    // Filter for a leaf and GC free function
                                    let ccall = if props.leaf && props.no_gc {
                                        self.count(block, Counter::inline_cfunc_optimized_send_count);
                                        self.push_insn(block, Insn::CCall { cfunc: cfunc_ptr, recv, args, name, owner, return_type, elidable })
                                    } else {
                                        if get_option!(stats) {
                                            self.count_not_inlined_cfunc(block, super_cme);
                                        }
                                        self.push_insn(block, Insn::CCallVariadic(Box::new(CCallVariadicData {
                                            cfunc: cfunc_ptr,
                                            recv,
                                            args,
                                            cme: super_cme,
                                            name,
                                            state,
                                            return_type,
                                            elidable,
                                            block: None,
                                        })))
                                    };
                                    self.make_equal_to(insn_id, ccall);
                                }

                                // Array-variadic: (self, args_ruby_array).
                                -2 => {
                                    self.push_insn_id(block, insn_id);
                                    self.set_dynamic_send_reason(insn_id, SuperNotOptimizedMethodType(MethodType::Cfunc));
                                    continue;
                                }
                                _ => unreachable!("unknown cfunc argc: {}", cfunc_argc)
                            }
                        } else if def_type == VM_METHOD_TYPE_ATTRSET {
                            let [val] = args[..] else {
                                self.push_insn_id(block, insn_id);
                                self.set_dynamic_send_reason(insn_id, ArgcParamMismatch);
                                continue;
                            };
                            emit_super_call_guards(self, block, lookup_cme, current_cme, mid, state, frame_state_iseq, recv, self_check_classes);
                            let id = unsafe { get_cme_def_body_attr_id(super_cme) };
                            if let Some(profiled_type) = self.profiled_type_of_at(recv, state) {
                                self.try_emit_optimized_setivar(block, recv, id, val, profiled_type, state, None).unwrap_or_else(|counter| {
                                    self.count(block, counter);
                                    self.push_insn(block, Insn::SetIvar { self_val: recv, id, ic: std::ptr::null(), val, state });
                                });
                            } else {
                                self.push_insn(block, Insn::SetIvar { self_val: recv, id, ic: std::ptr::null(), val, state });
                            }
                            self.make_equal_to(insn_id, val);
                        } else {
                            // Other method types (not ISEQ, CFUNC or ATTRSET)
                            self.push_insn_id(block, insn_id);
                            self.set_dynamic_send_reason(insn_id, SuperNotOptimizedMethodType(MethodType::from(def_type)));
                            continue;
                        }
                    }
                    _ => { self.push_insn_id(block, insn_id); }
                }
            }
        }
    }

    /// Check whether a callee ISEQ can be inlined.
    fn can_inline(callee_iseq: IseqPtr) -> bool {
        // Inline callees with required, optional, post-required positional, keyword, and
        // block parameters, including callees that dispatch to a passed block with `yield`.
        // Double-splat (kwrest) and forwardable params stay out of the general
        // inliner for now. SendDirect argument emission normalizes rest params to a
        // packed Array, so the inliner can map that Array to the rest local.
        let params = unsafe { callee_iseq.params() };
        if params.flags.forwardable()
            || params.flags.has_kwrest()
        {
            incr_counter!(inline_reject_complex_params);
            return false;
        }

        // Reject callees whose environment pointer can escape (e.g., via binding).
        // TODO (nirvdrum 2026-04-15) The interaction between inlined frames and EP escape hasn't been verified.
        if iseq_ep_escaped(callee_iseq) {
            incr_counter!(inline_reject_ep_escapes);
            return false;
        }

        true
    }

    /// Decide whether an inlinable callee ISEQ is worth inlining into this
    /// function based on heuristics. `throw_targets` is the result of
    /// `inlined_block_throw_targets` for an inlined block, or None.
    fn should_inline(&self, callee_iseq: IseqPtr, cme: *const rb_callable_method_entry_t, throw_targets: Option<&InlinedBlockThrowTargets>, insns_at_pass_start: usize) -> bool {
        let threshold = get_option!(inline_threshold);
        if threshold == 0 {
            return false;
        }

        // User-supplied denylist of qualified method names (e.g. `User#name` or
        // `Foo.bar`). Lets us isolate the inliner's contribution from individual
        // problem methods without committing to a heuristic. Anonymous code paths
        // (blocks, procs without a stable method binding) can't be expressed in this
        // format, so they aren't matched and fall through to the rest of the checks.
        // `cme` is null for an inlined block (see `try_inline_block`), so this skips the
        // denylist for blocks. Otherwise it comes from a `SendDirect` and is safe to deref.
        if !cme.is_null() {
            let deny = unsafe { crate::options::OPTIONS.as_ref() }.map(|o| &o.inline_deny);
            if deny.is_some_and(|d| !d.is_empty()) {
                let owner = unsafe { (*cme).owner };
                let method_id = unsafe { get_def_original_id((*cme).def) };
                let qualified = qualified_method_name(owner, method_id);
                if deny.unwrap().contains(&qualified) {
                    incr_counter!(inline_reject_denied);
                    return false;
                }
            }
        }

        // Builtins marked `Primitive.attr! :always_inline` skip the size heuristics below:
        // they are small wrappers (e.g. BasicObject#!=) where the frame push costs more
        // than the body, so they should be inlined even in callers that have exhausted
        // their budget. `can_inline` still gates them on correctness.
        let builtin_attrs = unsafe { rb_jit_iseq_builtin_attrs(callee_iseq) };
        if builtin_attrs & BUILTIN_ATTR_ALWAYS_INLINE != 0 {
            return true;
        }

        // Inlining a block whose `break` or `return` can skip a `throw` saves an expensive
        // interpreter re-entry, so skip the size and budget heuristics for it. This is
        // bounded by the number of `yield`s to literal blocks in the methods inlined in this
        // pass, since each of them inlines its own copy of the block.
        if throw_targets.is_some() {
            return true;
        }

        // Per-caller cumulative budget. Once that count crosses the budget, every further callee
        // is rejected and the optimization fixed-point loop reaches its terminal iteration. See
        // `Options::inline_budget` for the full unit/semantics caveat.
        let budget = get_option!(inline_budget);
        if budget != INLINE_BUDGET_UNLIMITED && (insns_at_pass_start > budget || self.num_instructions > budget) {
            incr_counter!(inline_reject_budget_exceeded);
            return false;
        }

        // Check callee bytecode size against threshold.
        let callee_size = unsafe { get_iseq_encoded_size(callee_iseq) } as usize;
        if callee_size > threshold {
            incr_counter!(inline_reject_too_large);
            return false;
        }

        true
    }

    /// Inline method calls by replacing eligible SendDirect instructions with the
    /// callee's HIR body. Returns true if any inlining occurred.
    fn inline_methods(&mut self) -> bool {
        // Bail early if inlining is disabled.
        if get_option!(inline_threshold) == 0 {
            return false;
        }

        // Make sure we sample `self.insns.len()` at the beginning of the pass. `should_inline`
        // checks it against the inlining budget so that every SendDirect that exists at the start
        // of the pass is judged by the size of the caller. If we checked only `num_instructions`,
        // callers would inline several times more and could exhaust the code region (e.g. 30k_ifelse).
        // TODO: Check only `num_instructions` with a lower `inline_budget` and remove this.
        let insns_at_pass_start = self.insns.len();

        let mut did_inline = false;

        // Worklist of blocks left to scan for inlinable SendDirects. Seeded with
        // the function's current RPO so we visit every existing block, and
        // extended with each continuation block we create below. Inlining a SendDirect
        // splits its block: pre-Send instructions stay in `block` and the post-Send
        // tail moves to a fresh `continuation`. That tail may contain further
        // SendDirects that were present before this call started, so queueing
        // `continuation` ensures they get a chance to inline as well.
        //
        // The callee body blocks emitted by add_iseq_to_hir are deliberately
        // NOT enqueued: any Sends they contain are next-level work that only becomes
        // inlinable after a later type_specialize pass promotes them to SendDirect.
        // The exceptions are a callee with a literal block that may throw, whose `yield`s inline the
        // block in this pass, and one whose literal block may `return`. See inlined_block_throw_targets.
        // Each entry pairs a block with whether callees inlined from it may also inline returning blocks,
        // bounding each pass to at most three levels (method, yielder, block).
        let mut worklist: VecDeque<(BlockId, bool)> = self.reverse_post_order().into_iter().map(|b| (b, true)).collect();

        // Method frames inlined in this pass with a literal block that may throw, keyed by the
        // caller Snapshot that FrameStates in the frame point to. See inlined_block_throw_targets.
        let mut yielders: HashMap<InsnId, InlinedYielder> = HashMap::new();
        // Return blocks of method frames inlined in this pass whose literal block may `return`, keyed the same way
        let mut return_blocks: HashMap<InsnId, BlockId> = HashMap::new();

        while let Some((block, inline_returning_block)) = worklist.pop_front() {
            // Walk this block looking for an inlinable SendDirect. Under the
            // basic-block invariant, the terminator is the last instruction in
            // the block and SendDirect is never a terminator (it has an
            // output), so every SendDirect lives in the block body and its
            // position can be found by a linear scan. We commit at most one
            // inline per block visit; the post-Send tail that moves to the
            // continuation is rescanned when that continuation comes off the
            // worklist. The cursor below advances past SendDirects we reject
            // (denylist, compile failure, no-return callee) so that a later,
            // inlinable SendDirect in the same block still gets a chance.
            let mut search_start = 0;
            loop {
                let Some(offset) = self.blocks[block].insns[search_start..].iter()
                    .position(|&id| self.is_send_direct(id) || self.is_invoke_block_iseq_direct(id))
                else {
                    break;
                };
                let send_pos = search_start + offset;

                let send_insn_id = self.blocks[block].insns[send_pos];
                let send = self.resolve(send_insn_id);
                let (inline_call, cme, iseq, jit_entry_idx, call_block, state, exit_state, args_len) = match send.insn(self) {
                    Insn::SendDirect(data) => {
                        let SendDirectData { recv, cme, iseq, jit_entry_idx, block, state, exit_state, .. } = **data;
                        (InlineCall::Send { recv }, cme, iseq, jit_entry_idx, block, state, exit_state, data.args.len())
                    }
                    // `can_direct_invoke_block_iseq` only accepts blocks with lead parameters, so it uses
                    // JIT entry 0 (no optional arguments). A stack overflow exists with `state` to rerun the `yield`.
                    &Insn::InvokeBlockIseqDirect { iseq, captured, ref args, state } =>
                        (InlineCall::InvokeBlock { captured }, ptr::null(), iseq, 0, None, state, state, args.len()),
                    _ => unreachable!("position {send_insn_id} is not a SendDirect or InvokeBlockIseqDirect"),
                };
                // TODO(max): If we accept BlockArg here, we need to change the folding of Defined
                // in HIR construction for the defined opcode to check the send flags of the method
                // being inlined, too.
                assert!(!matches!(call_block, Some(BlockHandler::BlockArg)), "BlockArg in SendDirect");
                // Inlining assumes a known block, but a specval block handler is only known at run time.
                if matches!(call_block, Some(BlockHandler::SpecVal(_))) {
                    search_start = send_pos + 1;
                    continue;
                }

                // For an inlined block, find where its `break` and non-local `return` can go.
                let throw_targets = match inline_call {
                    InlineCall::Send { .. } => None,
                    InlineCall::InvokeBlock { .. } => self.inlined_block_throw_targets(&yielders, &return_blocks, InlineFramePop { iseq, argc: args_len, state }),
                };

                // Apply the cheap optimization heuristics (size, budget, denylist)
                // before can_inline's more expensive elibility checks. This allows
                // oversized callees to bail out early. Both guards must pass.
                if !self.should_inline(iseq, cme, throw_targets.as_ref(), insns_at_pass_start) || !Self::can_inline(iseq) {
                    search_start = send_pos + 1;
                    continue;
                }

                // Snapshot the caller's HIR length so we can roll back if compiling
                // the callee fails or its body has no return paths. add_iseq_to_hir
                // appends to the caller in place, so on rejection we truncate the
                // instruction, type, and block tables back to these lengths,
                // discarding the partial translation. Union-find needs no snapshot:
                // HIR construction only appends instructions and never calls
                // make_equal_to or find, so the forwarding table is untouched between
                // here and the rejection points below. The original block isn't
                // touched until we commit to the inline below, so rejection paths
                // only need to advance the search cursor without restoring it.
                let pre_insns_len = self.insns.len();
                let pre_insn_types_len = self.insn_types.len();
                let pre_blocks_len = self.blocks.len();

                // Pick the callee body entry matching how many optional parameters
                // the caller actually filled. Entry index `k` is where execution
                // begins when `lead_num + k + post_num + kw_num` arguments are
                // passed: it runs the default-init code for the remaining
                // `opt_num - k` optionals (if any) before falling through into the
                // post-default body. SendDirect argument planning records the matching
                // `jit_entry_idx` before packing the caller args, so do not recover the optional
                // positional count from args.len() here.
                let passed_opt_num = jit_entry_idx as usize;
                let callee_args = ArgumentLayout::new(iseq, passed_opt_num);

                // Create the continuation block before translating the callee so it
                // can serve as the return_block argument; the callee's leaves become
                // Jumps to this block directly during translation. The continuation
                // is included in the pre-state snapshot above so a rollback also
                // discards it. Execution resumes in the caller at the instruction
                // following the call, so label the block with that index rather than
                // the enclosing block's start.
                let call_state = self.frame_state(state);
                let continuation = self.new_block(call_state.insn_idx() as u32 + insn_len(call_state.get_opcode() as usize));

                // Inlining works top-down: a method's own calls only become inlinable in a
                // later fixed-point iteration, except for its `yield`s to a literal block that
                // may throw (see the worklist above). So, the call site's depth is known here.
                // The callee sits one level deeper (caller_depth + 1).
                let caller_depth = self.frame_depth(state);

                // The callee's perspective of the stack is with the receiver and arguments popped off.
                // Unlike a method call, `yield` has no receiver on the stack.
                let recv_slots = usize::from(matches!(inline_call, InlineCall::Send { .. }));
                let caller_stack_size = call_state.stack_size() - args_len - recv_slots;
                let post_send_caller = self.new_insn(Insn::Snapshot { state: Box::new(call_state.with_stack_size(caller_stack_size)) });
                let mode = AddIseqMode::Inlined {
                    return_block: continuation,
                    caller: post_send_caller,
                    depth: caller_depth + 1,
                    jit_entry_idx: passed_opt_num,
                    block: call_block,
                    throw_targets,
                };
                // The callee records its lexical scope when it's compiled on its own, which may not
                // have happened yet. The frames of an ISEQ method have the cref of the method entry.
                if !cme.is_null() {
                    update_cref(iseq, unsafe { rb_zjit_cme_cref(cme) });
                }
                let add_result = match add_iseq_to_hir(self, iseq, mode) {
                    Ok(r) => r,
                    Err(_) => {
                        self.insns.truncate(pre_insns_len);
                        self.insn_types.truncate(pre_insn_types_len);
                        self.blocks.truncate(pre_blocks_len);
                        incr_counter!(inline_reject_compile_failure);
                        search_start = send_pos + 1;
                        continue;
                    }
                };

                let has_returning_block = inline_returning_block
                    && matches!(inline_call, InlineCall::Send { .. })
                    && iseq_has_literal_block_with_return(iseq);
                if has_returning_block && did_inline {
                    // Refresh caller types before splitting `block`, while the call is still a
                    // SendDirect and all previous inlined methods have closed return blocks.
                    self.infer_types();
                }
                let has_returning_block = has_returning_block && !self.type_of(send_insn_id).bit_equal(types::Empty);

                // Bump the rough estimate of new instructions added by inlining this function
                self.num_instructions += self.insns.len() - pre_insns_len;

                // Past the point of no return: commit the inlining.
                match inline_call {
                    InlineCall::Send { .. } => incr_counter!(inline_method_count),
                    InlineCall::InvokeBlock { .. } => incr_counter!(inline_block_count),
                }
                did_inline = true;
                let throwing_blockiseq = match call_block {
                    Some(BlockHandler::BlockIseq(blockiseq)) if crate::codegen::block_iseq_may_throw(blockiseq) => Some(blockiseq),
                    _ => None,
                };
                if let Some(blockiseq) = throwing_blockiseq {
                    let pop = InlineFramePop { iseq, argc: args_len, state };
                    yielders.insert(post_send_caller, InlinedYielder { blockiseq, return_block: continuation, pop });
                }
                if has_returning_block {
                    return_blocks.insert(post_send_caller, continuation);
                }

                let args = match send.insn(self) {
                    Insn::SendDirect(data) => data.args.to_vec(),
                    Insn::InvokeBlockIseqDirect { args, .. } => args.clone(),
                    _ => unreachable!("position {send_insn_id} is not a SendDirect or InvokeBlockIseqDirect"),
                };

                // Split the original block at the SendDirect's position. Pre-Send
                // instructions stay in `block`; the SendDirect itself is consumed
                // (we alias its uses to the continuation's return-value Param
                // below); everything after, including the original terminator,
                // moves onto the continuation. We split before adding new
                // instructions to either block so that the param-initialization
                // constants land in `block` at the correct position (after the
                // pre-Send body, before the PushLightweightFrame and Jump we add
                // last).
                let tail = self.blocks[block].insns.split_off(send_pos);
                debug_assert!(self.is_send_direct(tail[0]) || self.is_invoke_block_iseq_direct(tail[0]));

                let callee_entry_body_block = add_result.body_entry_block
                    .expect("inlined compilation always produces a body entry block");

                // The callee's body entry block takes self followed by its locals in local table
                // order. The caller passes its arguments without gaps, so `ArgumentLayout` maps
                // each local back to the argument that initializes it. The kw_bits argument is a
                // fixnum constant, so `checkkeyword` in the inlined body lowers to a
                // `FixnumBitCheck` against a constant.
                let callee_body_params: Vec<InsnId> = self.blocks[callee_entry_body_block].params.clone();
                assert_eq!(callee_args.num_locals(), callee_body_params.len() - 1, "inlined callee's body entry block disagrees with its local table");
                assert_eq!(callee_args.native_arg_count(), 1 + args.len() + usize::from(callee_args.has_block_param()), "inlined call disagrees with callee entry");

                // First param is self. A block's self is the self captured when the block was created.
                let recv = match inline_call {
                    InlineCall::Send { recv } => recv,
                    InlineCall::InvokeBlock { captured } => {
                        let offset: i32 = std::mem::offset_of!(rb_captured_block, self_).try_into().unwrap();
                        self.load_field(block, captured, FieldName::captured_self, offset, types::BasicObject)
                    }
                };
                if !callee_body_params.is_empty() {
                    self.make_equal_to(callee_body_params[0], recv);
                }

                // Next params are locals.
                for (local_idx, &param_id) in callee_body_params[1..].iter().enumerate() {
                    if let Some(arg) = callee_args.packed_arg(local_idx, &args) {
                        self.make_equal_to(param_id, arg);
                    } else {
                        // An optional parameter the caller omitted, the block parameter, or a
                        // non-parameter local. They all start as nil.
                        let nil = self.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
                        self.insn_types[nil] = self.infer_type(nil);
                        self.make_equal_to(param_id, nil);
                    }
                }

                // Clear the callee body entry block's params since we've aliased
                // them via make_equal_to rather than passing them as branch
                // arguments. This keeps validation happy (the Jump passes 0 args).
                self.blocks[callee_entry_body_block].params.clear();

                // Set up the continuation block: a single Param merges all return
                // values jumped in from the callee's leaves, then PopLightweightFrame
                // unwinds the inlined frame before any post-call code runs. The
                // tail collected above (post-Send instructions plus the original
                // terminator) is grafted on after, skipping the SendDirect at
                // tail[0] which is being consumed.
                let return_val_param = self.push_insn(continuation, Insn::Param);
                self.push_insn(continuation, Insn::PopInlineFrame {
                    iseq,
                    argc: args.len(),
                    state,
                });

                // Start at 1 to skip over the SendDirect at position 0.
                for &id in &tail[1..] {
                    self.push_insn_id(continuation, id);
                }

                // The original SendDirect result is now the continuation's return value param.
                self.make_equal_to(send_insn_id, return_val_param);

                // Keep the caller FrameState that inlined callee Snapshots point at
                // as a distinct Snapshot instead of rewriting the consumed SendDirect.
                self.push_insn_id(block, post_send_caller);

                // Insert PushLightweightFrame and jump to callee body entry.
                let captured = if let InlineCall::InvokeBlock { captured } = inline_call { Some(captured) } else { None };
                self.push_insn(block, Insn::PushInlineFrame {
                    iseq, cme, recv, num_args: args.len().try_into().unwrap(), block: call_block, state, exit_state, captured,
                });
                self.count(block, if captured.is_some() { Counter::inline_block_optimized_send_count } else { Counter::inline_iseq_optimized_send_count });
                self.push_insn(block, Insn::Jump(BranchEdge {
                    target: callee_entry_body_block,
                    args: vec![],
                }));

                // Append the callee's profile entries. The callee body was emitted directly into
                // this Function, so its Snapshot and operand InsnIds already live in caller space.
                if let Some(caller_profiles) = self.profiles.as_mut() {
                    caller_profiles.append(&add_result.profiles);
                } else {
                    self.profiles = Some(add_result.profiles);
                }

                // The post-Send tail now lives in `continuation` and may itself
                // contain further inlinable SendDirects. Queue it at the same level as
                // `block`; nested callee blocks are pushed to the front so each method's
                // returning blocks finish before the next top-level call is inlined.
                if inline_returning_block {
                    worklist.push_back((continuation, true));
                } else {
                    worklist.push_front((continuation, false));
                }

                // The callee's `yield`s to a literal block are InvokeBlockIseqDirect already.
                // If the block may throw, inline it in this pass, while the frames that its
                // `break` or non-local `return` unwinds are known.
                let callee_blocks = if has_returning_block {
                    let blocks = self.infer_types_until(callee_entry_body_block, continuation);
                    // Specialize returning-block calls with known receiver types now, so the block's
                    // `return` can jump to `continuation` before any pass optimizes it.
                    self.type_specialize_blocks(blocks.clone(), &HashMap::new(), |fun, insn| matches!(
                        insn,
                        &Insn::Send { recv, state, block: Some(BlockHandler::BlockIseq(blockiseq)), .. }
                            if block_iseq_has_return(blockiseq)
                                && !matches!(fun.resolve_receiver_type(recv, fun.type_of(recv), state), ReceiverTypeResolution::NoProfile)
                    ));
                    blocks
                } else if throwing_blockiseq.is_some() {
                    (pre_blocks_len..self.blocks.len()).map(BlockId::from).filter(|&b| b != continuation).collect()
                } else {
                    vec![]
                };
                for callee_block in callee_blocks.into_iter().rev() {
                    worklist.push_front((callee_block, false));
                }

                // Done with this block: the rest of it is in `continuation`.
                break;
            }
        }

        if did_inline {
            self.infer_types();
        }

        did_inline
    }

    /// Find where a `break` or non-local `return` from an inlined block can go without a `throw`.
    /// It involves three control frames (`rb_control_frame_t`, not native frames):
    ///
    /// * the block frame, which is about to be inlined
    /// * the method frame that yields to the block. It must have been inlined with the block as
    ///   its literal block in this `inline_methods` pass.
    /// * the block's parent frame, which called the method. It's the block's local frame if a
    ///   `return` can skip the `throw`.
    ///
    /// Like vm_throw_start() and vm_exec_handle_exception(), a `return` pops the first two frames and
    /// returns from the local frame. This gives up when popping a frame would run an ensure clause.
    fn inlined_block_throw_targets(&self, yielders: &HashMap<InsnId, InlinedYielder>, return_blocks: &HashMap<InsnId, BlockId>, block_pop: InlineFramePop) -> Option<InlinedBlockThrowTargets> {
        // The `yield` must be in the method frame. If it were in a block in the method,
        // the caller of `yield_state` would be the caller Snapshot of the block's frame.
        let yield_state = self.frame_state_ref(block_pop.state);
        let yielder = yielders.get(&yield_state.caller()?)?;
        if yielder.blockiseq != block_pop.iseq {
            return None;
        }
        let yield_epc = u32::try_from(yield_state.insn_idx()).unwrap() + insn_len(YARVINSN_invokeblock.to_usize());
        if unsafe { rb_zjit_iseq_ensure_covers_p(yielder.pop.iseq, yield_epc) } {
            return None;
        }

        // `return` returns from the local frame if it's a method frame whose ensure clause doesn't
        // cover the call, which is where `return_block` starts. A local frame without a caller is
        // not an inlined frame, so it's the frame of the ISEQ that this function compiles.
        let parent_state = self.frame_state_ref(yielder.pop.state);
        let call_epc = self.blocks[yielder.return_block].insn_idx;
        let return_target = if unsafe { rb_get_iseq_body_type(parent_state.iseq) } != ISEQ_TYPE_METHOD
            || unsafe { rb_zjit_iseq_ensure_covers_p(parent_state.iseq, call_epc) } {
            None
        } else if let Some(parent_caller) = parent_state.caller() {
            return_blocks.get(&parent_caller).copied().map(InlinedReturnTarget::Jump)
        } else {
            Some(InlinedReturnTarget::Return)
        };
        // `break` resumes the parent frame after the call, unless the catch table makes it an orphan
        let break_target = unsafe { rb_zjit_iseq_break_lands_p(parent_state.iseq, block_pop.iseq, call_epc) }
            .then_some(yielder.return_block);

        // A `throw` fires b_return and return for the frames it unwinds, as their `leave` would.
        // A direct return fires nothing, so keep the `throw` when a TracePoint may listen for them.
        if [block_pop.iseq, yielder.pop.iseq, parent_state.iseq].into_iter().any(|iseq| unsafe { rb_zjit_iseq_return_traced_p(iseq) }) {
            return None;
        }

        // The block needs a `throw` that becomes a jump or a Return, or there is nothing to skip
        let throw_has_target = |throw_state: u32| match throw_state & VM_THROW_STATE_MASK {
            RUBY_TAG_BREAK => break_target.is_some(),
            RUBY_TAG_RETURN => return_target.is_some(),
            _ => false,
        };
        if !iseq_any_throw(block_pop.iseq, |throw_state, epc| throw_has_target(throw_state) && block_throw_unwinds(block_pop.iseq, throw_state, epc)) {
            return None;
        }
        Some(InlinedBlockThrowTargets { block_pop, yielder_pop: yielder.pop, break_target, return_target })
    }

    fn load_shape(&mut self, block: BlockId, recv: InsnId) -> InsnId {
        self.load_field(block, recv, FieldName::shape_id, unsafe { rb_shape_id_offset() }, types::CShape)
    }

    fn guard_shape(&mut self, block: BlockId, val: InsnId, expected: ShapeId, state: InsnId, recompile: Option<Recompile>) -> InsnId {
        self.push_insn(block, Insn::GuardBitEquals {
            val,
            expected: Const::CShape(expected),
            reason: Box::new(SideExitReason::GuardShape(expected)),
            state,
            recompile,
        })
    }

    fn load_ivar_c_call(&mut self, block: BlockId, recv: InsnId, ivar_index: attr_index_t) -> InsnId {
        // rb_ivar_get_at can raise Ractor::IsolationError on classes and modules.
        let ivar_index_insn = self.push_insn(block, Insn::Const { val: Const::CAttrIndex(ivar_index) });
        self.push_insn(block, Insn::CCall {
            cfunc: rb_ivar_get_at_no_ractor_check as *const u8,
            recv,
            args: vec![ivar_index_insn],
            name: ID!(rb_ivar_get_at_no_ractor_check),
            owner: Qnil,
            return_type: types::BasicObject,
            elidable: true })
    }

    fn load_ivar_embedded(&mut self, block: BlockId, recv: InsnId, id: ID, ivar_index: attr_index_t) -> InsnId {
        // See ROBJECT_FIELDS() from include/ruby/internal/core/robject.h
        let offset = ROBJECT_OFFSET_AS_ARY
            + (SIZEOF_VALUE * ivar_index.to_usize()) as i32;
        self.load_field(block, recv, id.into(), offset, types::BasicObject)
    }

    /// Guard that `recv` is a heap allocated object
    fn guard_heap(&mut self, block: BlockId, recv: InsnId, state: InsnId) -> InsnId {
        self.push_insn(block, Insn::GuardType { val: recv, guard_type: types::HeapBasicObject, state, recompile: None })
    }

    fn load_ivar(&mut self, block: BlockId, self_val: InsnId, recv_type: ProfiledType, id: ID) -> InsnId {
        // Too-complex shapes use hash tables; rb_shape_get_iv_index doesn't support them.
        // Callers must filter these out before calling load_ivar.
        assert!(!recv_type.shape().is_complex(), "load_ivar called with too-complex shape");
        let mut ivar_index: attr_index_t = 0;
        if ! unsafe { rb_shape_get_iv_index(recv_type.shape().0, id, &mut ivar_index) } {
            // If there is no IVAR index, then the ivar was undefined when we
            // entered the compiler.  That means we can just return nil for this
            // shape + iv name
            return self.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
        }

        let layout = recv_type.shape().layout();
        // Callers must take the SingleRactorMode patch point before specializing a class read.
        debug_assert!(layout != ShapeLayout::RClass || !unsafe { rb_jit_multi_ractor_p() });

        match layout {
            ShapeLayout::RClass | ShapeLayout::Extended => {
                let offset = if layout == ShapeLayout::RClass {
                    RCLASS_OFFSET_PRIME_FIELDS_OBJ
                } else {
                    TDATA_OFFSET_FIELDS_OBJ
                };

                let fields_obj = self.load_field(block, self_val, FieldName::fields_obj, offset, types::IMemo);
                // All fields objects are embedded
                self.load_ivar_embedded(block, fields_obj, id, ivar_index)
            },
            ShapeLayout::RObject => {
                self.load_ivar_embedded(block, self_val, id, ivar_index)
            },
            ShapeLayout::Other => {
                // Non-T_OBJECT, non-class/module, non-typed-data: fall back to C call
                self.load_ivar_c_call(block, self_val, ivar_index)
            }
        }
    }

    fn getivar_fallback_reason(resolution: ReceiverTypeResolution, ic: *const iseq_inline_iv_cache_entry) -> Counter {
        match resolution {
            ReceiverTypeResolution::Megamorphic => Counter::getivar_fallback_megamorphic,
            ReceiverTypeResolution::SkewedMegamorphic { .. } => Counter::getivar_fallback_skewed_megamorphic,
            ReceiverTypeResolution::Polymorphic => Counter::getivar_fallback_polymorphic,
            ReceiverTypeResolution::NoProfile if ic.is_null() => Counter::getivar_fallback_no_profile_missing_ic,
            ReceiverTypeResolution::NoProfile => Counter::getivar_fallback_no_profile,
            _ => Counter::getivar_fallback_not_monomorphic,
        }
    }

    /// Reading an ivar off a class or module is Ractor-dependent: only the owner Ractor may
    /// write them, and a non-owner must check that the value it reads is shareable. Any other
    /// receiver is Ractor-independent, because a shareable object's ivars can no longer change
    /// and an unshareable one is only reachable from its own Ractor.
    fn assume_ivar_read_ractor_independent(&mut self, block: BlockId, shape: ShapeId, state: InsnId) -> bool {
        shape.layout() != ShapeLayout::RClass || self.assume_single_ractor_mode(block, state)
    }

    fn try_emit_optimized_getivar(&mut self, block: BlockId, self_val: InsnId, id: ID, profiled_type: ProfiledType, state: InsnId) -> Result<InsnId, Counter> {
        if profiled_type.flags().is_immediate() {
            // Instance variable lookups on immediate values are always nil
            return Err(Counter::getivar_fallback_immediate);
        }
        assert!(profiled_type.shape().is_valid());
        if profiled_type.shape().is_complex() {
            // too-complex shapes can't use index access
            return Err(Counter::getivar_fallback_complex);
        }
        if self.policy.no_side_exits {
            // On the final version, skip GetIvar shape specialization.
            // iseq_to_hir already generates polymorphic branches with a
            // GetIvar C call fallback for getinstancevariable, so we don't
            // need to wrap it again here.
            return Err(Counter::getivar_fallback_no_side_exits);
        }
        if !self.assume_ivar_read_ractor_independent(block, profiled_type.shape(), state) {
            return Err(Counter::getivar_fallback_multi_ractor);
        }
        let self_val = self.guard_heap(block, self_val, state);
        let shape = self.load_shape(block, self_val);
        self.guard_shape(block, shape, profiled_type.shape(), state, Some(Recompile));
        Ok(self.load_ivar(block, self_val, profiled_type, id))
    }

    fn prepare_optimized_setivar(&mut self, id: ID, profiled_type: ProfiledType) -> Result<SetIvarSpec, Counter> {
        if profiled_type.flags().is_immediate() {
            // Instance variable writes on immediate values raise.
            return Err(Counter::setivar_fallback_immediate);
        }

        let extended_robject = match profiled_type.shape().layout() {
            ShapeLayout::RObject => false,
            ShapeLayout::Extended if profiled_type.flags().is_t_object() => true,
            _ => return Err(Counter::setivar_fallback_not_t_object),
        };

        assert!(profiled_type.shape().is_valid());
        if profiled_type.shape().is_frozen() {
            // Can't set ivars on frozen objects
            return Err(Counter::setivar_fallback_frozen);
        }
        if profiled_type.shape().is_complex() {
            // too-complex shapes can't use index access
            return Err(Counter::setivar_fallback_complex);
        }
        let mut ivar_index: attr_index_t = 0;
        let mut next_shape = profiled_type.shape();
        if !unsafe { rb_shape_get_iv_index(profiled_type.shape().0, id, &mut ivar_index) } {
            // Updating the fields object's shape requires preserving its private layout and
            // capacity bits, which can differ from the owning RObject's. Existing ivars do not
            // change either shape, so they can still use the fast path.
            if extended_robject {
                return Err(Counter::setivar_fallback_shape_transition);
            }

            // Current shape does not contain this ivar; do a shape transition.
            let current_shape_id = profiled_type.shape();
            let class = profiled_type.class();
            // We're only looking at T_OBJECT so ignore all of the imemo stuff.
            assert!(profiled_type.flags().is_t_object());
            next_shape = ShapeId(unsafe { rb_shape_transition_add_ivar_no_warnings(current_shape_id.0, id, class) });
            // If the VM ran out of shapes, or this class generated too many leaf,
            // it may be de-optimized into OBJ_COMPLEX_SHAPE (hash-table).
            let new_shape_complex = unsafe { rb_jit_shape_complex_p(next_shape.0) };
            // TODO(max): Is it OK to bail out here after making a shape transition?
            if new_shape_complex {
                return Err(Counter::setivar_fallback_new_shape_complex);
            }
            let ivar_result = unsafe { rb_shape_get_iv_index(next_shape.0, id, &mut ivar_index) };
            assert!(ivar_result, "New shape must have the ivar index");
            let current_capacity = unsafe { rb_jit_shape_capacity(current_shape_id.0) };
            let next_capacity = unsafe { rb_jit_shape_capacity(next_shape.0) };
            // If the new shape has a different capacity, or is COMPLEX, we'll have to
            // reallocate it.
            let needs_extension = next_capacity != current_capacity;
            if needs_extension {
                return Err(Counter::setivar_fallback_new_shape_needs_extension);
            }
            // Fall through to preparing the ivar write.
        }

        Ok(SetIvarSpec { profiled_type, ivar_index, next_shape })
    }

    fn emit_optimized_setivar(&mut self, block: BlockId, self_val: InsnId, id: ID, val: InsnId, spec: SetIvarSpec) {
        let offset = ROBJECT_OFFSET_AS_ARY + (SIZEOF_VALUE * spec.ivar_index.to_usize()) as i32;

        // See ROBJECT_FIELDS() from include/ruby/internal/core/robject.h
        let (ivar_storage, embedded) = match spec.profiled_type.shape().layout() {
            ShapeLayout::RObject => { // AKA embedded
                (self_val, true)
            },
            ShapeLayout::Extended => {
                let fields = self.load_field(block, self_val, FieldName::as_heap, ROBJECT_OFFSET_AS_HEAP_FIELDS, types::IMemo);
                (fields, false)
            },
            ShapeLayout::Other | ShapeLayout::RClass => {
                panic!("This is a T_OBJECT only path (for now)")
            }
        };

        self.push_insn(block, Insn::StoreField { recv: ivar_storage, id: id.into(), offset, val, num_bits: types::BasicObject.num_bits() });
        self.write_barrier(block, ivar_storage, val);
        if spec.next_shape != spec.profiled_type.shape() {
            // Write the new shape ID
            let shape_id = self.push_insn(block, Insn::Const { val: Const::CShape(spec.next_shape) });
            let shape_id_offset = unsafe { rb_shape_id_offset() };

            if !embedded {
                // FIXME: We need to strip the SHAPE_ID_FL_PRIVATE_MASK from the shape for `ivar_storage`.
                // see `RBASIC_SET_SHAPE_ID`.
                // This path is currently dead code, see the FIXME in `prepare_optimized_setivar`
                self.push_insn(block, Insn::StoreField { recv: ivar_storage, id: FieldName::shape_id, offset: shape_id_offset, val: shape_id, num_bits: types::CShape.num_bits() });
            }
            self.push_insn(block, Insn::StoreField { recv: self_val, id: FieldName::shape_id, offset: shape_id_offset, val: shape_id, num_bits: types::CShape.num_bits() });
        }
    }

    fn try_emit_optimized_setivar(&mut self, block: BlockId, self_val: InsnId, id: ID, val: InsnId, profiled_type: ProfiledType, state: InsnId, recompile: Option<Recompile>) -> Result<(), Counter> {
        if self.policy.no_side_exits {
            // On the final version, don't add a shape guard without a fallback.
            return Err(Counter::setivar_fallback_no_side_exits);
        }
        let spec = self.prepare_optimized_setivar(id, profiled_type)?;
        let self_val = self.guard_heap(block, self_val, state);
        let shape = self.load_shape(block, self_val);
        self.guard_shape(block, shape, profiled_type.shape(), state, recompile);
        self.emit_optimized_setivar(block, self_val, id, val, spec);
        Ok(())
    }

    fn gen_patch_points_for_optimized_ccall(&mut self, block: BlockId, recv_class: VALUE, method_id: ID, cme: *const rb_callable_method_entry_struct, state: InsnId) {
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoTracePoint, state });
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::MethodRedefined { klass: recv_class, method: method_id, cme }, state });
    }

    /// Side exit back to the state after a send.
    /// Using the pre-send snapshot would re-execute the send in the interpreter.
    fn gen_post_send_no_ep_escape_patch_point(&mut self, block: BlockId, state: &FrameState, insn_idx: u32) {
        let iseq = state.iseq;
        let mut reload_state = state.clone();
        reload_state.insn_idx = insn_idx.to_usize();
        reload_state.pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };
        let reload_exit_id = self.push_insn(block, Insn::Snapshot { state: Box::new(reload_state) });
        self.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoEPEscape(iseq), state: reload_exit_id });
    }

    /// After a call that takes a block iseq, reload the locals that the block (or any iseq nested
    /// within it) may have written. This covers syntactically visible local writes where the
    /// environment does not escape. Exordinary modifications through `Binding` and debug.h APIs are
    /// handled via patchpoints.
    fn reload_locals_modified_by_block(
        &mut self,
        block: BlockId,
        iseq: IseqPtr,
        blockiseq: IseqPtr,
        state: &mut FrameState,
        ep_escaped: bool,
    ) {
        let to_reload: &mut dyn Iterator<Item = usize> = if ep_escaped {
            // Reload everything when working with an escaped environment
            &mut (0..state.locals.len())
        } else {
            // When not escaped, only reload syntactically visible local modifications
            let params = unsafe { iseq.params() };
            let block_param_local_idx: Option<usize> = if params.flags.has_block() {
                params.block_start.try_into().ok()
            } else {
                None
            };
            let outer_variables = unsafe { blockiseq.outer_variables() };
            &mut (0..state.locals.len()).filter(move |&local_idx| {
                let id = unsafe { rb_zjit_local_id(iseq, local_idx.try_into().unwrap()) };
                let access = outer_variables.local_access(id);
                if block_param_local_idx == Some(local_idx) {
                    // The block param slot is special: `getblockparam` come from a syntactic read,
                    // but operationally can write to the local slot. So, reload it whenever the
                    // block references it at all (read or write), not just on a setlocal.
                    access.is_some()
                } else {
                    access == Some(OuterLocalAccess::ReadWrite)
                }
            })
        };

        let mut base: Option<InsnId> = None;
        for local_idx in to_reload {
            let ep_offset = LocalEPOffset::from_local_idx(iseq, local_idx);
            let recv = *base.get_or_insert_with(|| {
                let base_insn = if !ep_escaped { Insn::LoadSP } else { Insn::GetEP { level: 0 } };
                self.push_insn(block, base_insn)
            });
            let val = if !ep_escaped {
                self.get_local_from_sp(block, iseq, recv, ep_offset, types::BasicObject)
            } else {
                self.get_local_from_ep(block, iseq, recv, ep_offset, 0, types::BasicObject)
            };
            state.setlocal(ep_offset, val);
        }
    }

    /// Before a call that may observe this frame, put the locals in `spilled` into frame memory
    /// and return the `Snapshot` that the call should use as its deopt state. Returns `None` when
    /// there is nothing to spill, so callers keep the snapshot they already have.
    ///
    /// Locals put in memory end up in the set [`field@FrameState::spilled_locals`].
    fn spill_locals(&mut self, block: BlockId, state: &FrameState, spilled: LocalSet, ep_escaped: bool) -> Option<InsnId> {
        if spilled.is_empty() {
            return None;
        }
        if !ep_escaped {
            let iseq = state.iseq;
            let mut sp: Option<InsnId> = None;
            for local_idx in 0..state.locals.len() {
                if !spilled.get(local_idx) {
                    continue;
                }
                let val = state.locals[local_idx];
                let ep_offset = LocalEPOffset::from_local_idx(iseq, local_idx);
                let local_id = unsafe { rb_zjit_local_id(iseq, local_idx.try_into().unwrap()) };
                let recv = *sp.get_or_insert_with(|| self.push_insn(block, Insn::LoadSP));
                self.push_insn(block, Insn::StoreField {
                    recv,
                    id: local_id.into(),
                    offset: ep_offset.bp_disp(),
                    val,
                    num_bits: types::BasicObject.num_bits(),
                });
            }
        }
        let mut spilled_state = state.clone();
        spilled_state.spilled_locals = spilled;
        Some(self.push_insn(block, Insn::Snapshot { state: Box::new(spilled_state) }))
    }

    fn count_not_inlined_cfunc(&mut self, block: BlockId, cme: *const rb_callable_method_entry_t) {
        let owner = unsafe { (*cme).owner };
        let called_id = unsafe { (*cme).called_id };
        let qualified_method_name = qualified_method_name(owner, called_id);
        let not_inlined_cfunc_counter_pointers = ZJITState::get_not_inlined_cfunc_counter_pointers();
        let counter_ptr = not_inlined_cfunc_counter_pointers.entry(qualified_method_name.clone()).or_insert_with(|| Box::new(0));
        let counter_ptr = &mut **counter_ptr as *mut u64;

        self.push_insn(block, Insn::IncrCounterPtr { counter_ptr });
    }

    fn count_iseq_calls(&mut self, block: BlockId) {
        let iseq_name = iseq_get_location(self.iseq, 0);
        let access_counter_ptrs = crate::state::ZJITState::get_iseq_calls_count_pointers();
        let counter_ptr = access_counter_ptrs.entry(iseq_name.to_string()).or_insert_with(|| Box::new(0));
        let counter_ptr: &mut u64 = counter_ptr.as_mut();

        self.push_insn(block, Insn::IncrCounterPtr { counter_ptr });
    }

    fn count_not_annotated_cfunc(&mut self, block: BlockId, send: InsnId, cme: *const rb_callable_method_entry_t) {
        let owner = unsafe { (*cme).owner };
        let called_id = unsafe { (*cme).called_id };
        let qualified_method_name = qualified_method_name(owner, called_id);
        let not_annotated_cfunc_counter_pointers = ZJITState::get_not_annotated_cfunc_counter_pointers();
        let counter_ptr = not_annotated_cfunc_counter_pointers.entry(qualified_method_name.clone()).or_insert_with(|| Box::new(0));
        let counter_ptr = &mut **counter_ptr as *mut u64;

        debug_assert!(self.insns[send].is_send());
        let counter = self.push_insn(block, Insn::IncrCounterPtr { counter_ptr });
        self.send_counters.insert(counter, send);
    }

    /// Convert `Send` instructions with no profile data into `SideExit` with recompile info.
    /// This runs after strength reduction passes (type_specialize, inline) so
    /// that sends that can be optimized without profiling (e.g. known CFUNCs) are already handled.
    /// The remaining no-profile sends are turned into side exits that trigger recompilation with
    /// fresh profile data.
    fn convert_no_profile_sends(&mut self) {
        // On the final version, recompilation is not possible, so converting sends to
        // SideExits would just add overhead (the exit fires every time without benefit).
        // Keep them as Send fallbacks so the interpreter handles them directly.
        let payload = get_or_create_iseq_payload(self.iseq);
        if payload.versions.len() + 1 >= crate::codegen::max_iseq_versions() {
            return;
        }
        for block in self.reverse_post_order() {
            let old_insns = std::mem::take(&mut self.blocks[block].insns);
            assert!(self.blocks[block].insns.is_empty());
            for insn_id in old_insns {
                match self.resolve(insn_id).insn(self) {
                    &Insn::Send { state, reason: SendFallbackReason::SendNoProfiles, .. } => {
                        self.push_insn(block, Insn::SideExit { state, reason: Box::new(SideExitReason::NoProfileSend), recompile: Some(Recompile) });
                        // SideExit is a terminator; don't add remaining instructions
                        break;
                    }
                    _ => {
                        self.push_insn_id(block, insn_id);
                    }
                }
            }
        }
    }

    /// ZJIT uses block parameters in HIR SSA representation.
    /// Sometimes, we can prove that a block param is only called with a single value.
    /// This pass identifies such trivial block params and replaces them with the concretized value.
    /// This produces a minimal SSA representation amenable to further optimizations.
    /// The implementation is inspired from algorithm 2 in <https://c9x.me/compile/bib/braun13cc.pdf>.
    fn remove_trivial_block_params(&mut self) {
        // Each block param is lifted to an abstract domain of ParamValues.
        // The lattice is simple. None is Bottom, Multiple is Top, and One is between both.
        // During analysis, all block params start with None.
        // New values passed to the block transition up the lattice.
        // Trivial block params have one unique value. This is the case we optimize away.
        // Lattice structure taken from cranelift: <https://github.com/bytecodealliance/wasmtime/blob/main/cranelift/codegen/src/remove_constant_phis.rs>
        #[derive(Clone, Copy)]
        enum ParamValue {
            None,
            One(InsnId),
            Many
        }

        impl ParamValue {
            fn update(&mut self, value: InsnId) {
                *self = match *self {
                    ParamValue::None => ParamValue::One(value),
                    ParamValue::One(original) if original != value => ParamValue::Many,
                    other => other
                };
            }
        }

        // Helper function to remove selected indices from a vec in place
        fn prune_vec_by_indices<T>(v: &mut Vec<T>, indices: &[usize]) {
            let mut i: usize = 0;
            v.retain(|_| {
                let valid_id = !indices.contains(&i);
                i += 1;
                valid_id
            })
        }

        fn block_terminator(fun: &Function, block_id: BlockId) -> InsnId {
            *fun.blocks[block_id].insns().last().unwrap()
        }

        // The extra `&`/`&mut` tokens borrow the boxed CondBranchHasType payload's edges with the
        // same mutability as the match ergonomics give the other arms' bindings.
        macro_rules! edges_of {
            ($insn:expr, $($borrow:tt)+) => {
                match $insn {
                    Insn::Jump(edge) => [Some(edge), None],
                    Insn::CondBranch { if_true, if_false, .. } => [Some(if_true), Some(if_false)],
                    Insn::CondBranchHasType(insn) => [Some($($borrow)+ insn.if_true), Some($($borrow)+ insn.if_false)],
                    Insn::CondBranchTest { if_true, if_false, .. } => [Some(if_true), Some(if_false)],
                    _ => [None, None],
                }.into_iter().flatten()
            };
        }

        fn outgoing_edges(fun: &Function, block_id: BlockId) -> impl Iterator<Item = &BranchEdge> {
            let insn_id = block_terminator(fun, block_id);
            edges_of!(&fun.insns[insn_id], &)
        }

        fn outgoing_edges_mut(fun: &mut Function, block_id: BlockId) -> impl Iterator<Item = &mut BranchEdge> {
            let insn_id = block_terminator(fun, block_id);
            edges_of!(&mut fun.insns[insn_id], &mut)
        }

        // Instantiate the domain for abstract interpretation.
        // We store possible param values for each block
        let mut param_values: Vec<Vec<ParamValue>> = self.blocks.iter().map(|block| vec![ParamValue::None; block.params.len()]).collect();

        let blocks = self.reverse_post_order();

        // Collect blocks that terminate with Jump or CondBranch instructions that pass at least one block param along.
        let blocks_sending_params: Vec<BlockId> = blocks.iter().copied()
            .filter(|&block_id|
                outgoing_edges(self, block_id).any(|edge| !edge.args.is_empty()))
            .collect();

        // We only need to update blocks that have params. (Blocks without params cannot be improved)
        let blocks_receiving_params: Vec<BlockId> = blocks.iter().copied()
            .filter(|&block_id|
                self.blocks[block_id].params().len() != 0)
            .collect();

        // Create a vec to represent trivial indices
        let max_params = blocks.iter().copied().map(|id| self.blocks[id].params.len()).max().unwrap_or(0);
        let mut trivial_indices: Vec<usize> = Vec::with_capacity(max_params);

        let mut changed = true;

        while changed {
            changed = false;

            // When trivial params are elided, the number of params per block can shrink.
            // When we reset each analysis loop, we do two things:
            // 1. Reset analysis state to None (bottom of the lattice)
            // 2. Shrink the number of params per row to match the params per block.
            //    This resizing occurs when former iterations have found and removed trivial params.
            for (row, block) in param_values.iter_mut().zip(&self.blocks) {
                row.truncate(block.params.len());
                row.as_mut_slice().fill(ParamValue::None);
            }

            // Scan through each jump, collecting edges with params to analyze from CondBranch and Jump insns.
            for block_id in &blocks_sending_params {
                // Use the results of abstract interpretation to update the states
                // Perform abstract interpretation
                for BranchEdge { target: block_id, args: params } in outgoing_edges(self, *block_id) {
                    for (i, param) in params.iter().enumerate() {
                        let param = self.find_id(*param);
                        // If the param is the same as passed into the block, it is a self loop and provides no new predecessor information.
                        if param == self.find_id(self.blocks[*block_id].params[i]) {
                            continue
                        }
                        param_values[*block_id][i].update(param);
                    }
                }
            }

            // Remove the trivial block params and fix up our SSA representation
            // This is done by as follows.
            // 1. Replace uses of the trivial params with the concretized value
            // 2. Remove trivial params from the basic block definition
            // 3. Remove trivial params from each CondBranch and Jump that targets the basic block that was just updated
            for block_id in &blocks_receiving_params {
                let block_preds = &param_values[*block_id];
                trivial_indices.clear();
                for (idx, state) in block_preds.iter().enumerate() {
                    if let ParamValue::One(_) = state {
                        trivial_indices.push(idx);
                    } else {
                        // If the param has a constant Ruby object associated with it, even if it
                        // is passed muliple InsnId, we can still optimize it away.
                        let param_id = self.blocks[*block_id].params[idx];
                        if let Some(obj) = self.type_of(param_id).ruby_object() {
                            let const_insn = self.prepend_insn(*block_id, Insn::Const { val: Const::Value(obj) });
                            self.insn_types[const_insn] = self.infer_type(const_insn);
                            self.make_equal_to(param_id, const_insn);
                            trivial_indices.push(idx);
                            changed = true;
                        }
                    }
                }

                // Replace uses of the trivial params with the concretized value
                for param_index in &trivial_indices {
                    if let ParamValue::One(insn_id) = block_preds[*param_index] {
                        self.make_equal_to(self.blocks[*block_id].params[*param_index], insn_id);
                        changed = true;
                    }
                }

                // Update the block
                prune_vec_by_indices(&mut self.blocks[*block_id].params, &trivial_indices);

                // Update the terminators (basic blocks can only branch at the terminator. This is where block params are passed)
                for jump_block_id in &blocks_sending_params {
                    for edge in outgoing_edges_mut(self, *jump_block_id) {
                        if edge.target == *block_id {
                            prune_vec_by_indices(&mut edge.args, &trivial_indices);
                        }
                    }
                }
            }
        }
    }


    fn optimize_load_store(&mut self) {
        for block in self.reverse_post_order() {
            let mut compile_time_heap: HashMap<(InsnId, i32), InsnId>  = HashMap::new();
            let old_insns = std::mem::take(&mut self.blocks[block].insns);
            let mut new_insns = Vec::with_capacity(old_insns.len());
            for insn_id in old_insns {
                let replacement_insn: InsnId = match self.resolve(insn_id).insn(self) {
                    &Insn::StoreField { recv, offset, val, .. } => {
                        let key = (self.chase_insn(recv), offset);
                        let heap_entry = compile_time_heap.get(&key).copied();
                        // TODO(Jacob): Switch from actual to partial equality
                        if Some(val) == heap_entry {
                            // If the value is already stored, short circuit and don't add an instruction to the block
                            continue
                        }
                        // TODO(Jacob): Add TBAA to avoid removing so many entries
                        compile_time_heap.retain(|(_, off), _| *off != offset);
                        compile_time_heap.insert(key, val);
                        insn_id
                    },
                    &Insn::LoadField { recv, offset, return_type, .. } => {
                        let key = (self.chase_insn(recv), offset);
                        match compile_time_heap.entry(key) {
                            std::collections::hash_map::Entry::Occupied(entry) => {
                                let cached_insn = *entry.get();

                                // TODO (nirvdrum 2026-06-04): Remove the return type guard and supporting code when the type checker becomes more accurate.
                                // If there's an an embedded<=>heap shape storage transition, it's possible for this `LoadField` to have a different return
                                // type than the cached entry (`CPtr` vs `BasicObject`). While the loaded value would be the same in either case, the
                                // difference in associated type causes type checking to fail. Consequently, we conservatively retain the duplicate `LoadField`.
                                // The `optimize_load_store_does_not_alias_loads_with_incompatible_return_types` test checks the problematic case.
                                let can_forward_cached_insn = match self.resolve(cached_insn).insn(self) {
                                    Insn::LoadField { return_type : cached_return_type,.. } => cached_return_type.is_subtype(return_type),
                                    _ => true
                                };

                                if can_forward_cached_insn {
                                    // If the value is stored already, we should short circuit.
                                    // However, we need to replace insn_id with its representative in the SSA union.
                                    self.make_equal_to(insn_id, cached_insn);
                                    continue
                                }
                            }
                            std::collections::hash_map::Entry::Vacant(_) => {
                                // If the value has not been accessed, cache a copy to optimize future loads or stores.
                                compile_time_heap.insert(key, insn_id);
                            }
                        }
                        insn_id
                    }
                    &Insn::WriteBarrier { .. } | &Insn::StringCoderange { .. } => {
                        // Both operations may update object flags. We must invalidate cached flag
                        // bits loads until the effect system can model individual fields.
                        let offset = RUBY_OFFSET_RBASIC_FLAGS;
                        compile_time_heap.retain(|(_, off), _| *off != offset);
                        insn_id
                    },
                    insn => {
                        // If an instruction affects memory and we haven't modeled it, the compile_time_heap is invalidated
                        if insn.effects_of().includes(Effect::write(abstract_heaps::Memory)) {
                            compile_time_heap.clear();
                        }
                        insn_id
                    }
                };
                new_insns.push(replacement_insn);
            }
            self.blocks[block].insns = new_insns;
        }
    }

    /// Fold a binary operator on fixnums.
    fn fold_fixnum_bop(&mut self, insn_id: InsnId, left: InsnId, right: InsnId, f: impl FnOnce(Option<i64>, Option<i64>) -> Option<i64>) -> InsnId {
        f(self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value())
            .filter(|&n| n >= (RUBY_FIXNUM_MIN as i64) && n <= RUBY_FIXNUM_MAX as i64)
            .map(|n| self.new_insn(Insn::Const { val: Const::Value(VALUE::fixnum_from_isize(n as isize)) }))
            .unwrap_or(insn_id)
    }

    /// Fold a binary predicate on fixnums.
    fn fold_fixnum_pred(&mut self, insn_id: InsnId, left: InsnId, right: InsnId, f: impl FnOnce(Option<i64>, Option<i64>) -> Option<bool>) -> InsnId {
        f(self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value())
            .map(|b| if b { Qtrue } else { Qfalse })
            .map(|b| self.new_insn(Insn::Const { val: Const::Value(b) }))
            .unwrap_or(insn_id)
    }

    /// Canonicalize: rewrite each operand through union-find and a map of the most recent `Guard*`
    /// for that value in the dominator tree. Forwards guarded values into branch-edge args (so
    /// `infer_types` narrows merge-block parameters and `fold_constants` drops redundant CFG-join
    /// guards) and ordinary in-block uses.
    ///
    /// `Guard*` substitutions are unconditional for dominated uses: a guard's side-exit semantics
    /// guarantee the substituted value type holds for every dominated use.
    ///
    /// `RefineType` is intentionally skipped: as constructed in HIR build right now, its narrowing
    /// is only valid on one branch arm, which would require dropping refine-derived rewrites at
    /// each `IfTrue`/`IfFalse`. Cross-arm refine forwarding is left for a follow-up
    /// dominator-scoped pass.
    ///
    /// Inspired by Cranelift's aegraph canonicalize step
    /// (<https://cfallin.org/blog/2026/04/09/aegraph/>).
    fn canonicalize(&mut self) {
        // TODO(max): Don't make so many maps. Instead, use either undo-redo or dominator numbering
        // information for dominator tree.
        let mut rewrite_maps: Vec<Option<HashMap<InsnId, InsnId>>> = vec![None; self.blocks.len()];
        let dominators = Dominators::new(self);
        for &block in dominators.cfi.reverse_post_order() {
            let mut rewrite_map = rewrite_maps[dominators.idom(block)].clone().unwrap_or_else(|| HashMap::new());
            for i in 0..self.blocks[block].insns.len() {
                let insn_id = self.blocks[block].insns[i];
                let canonical_id = self.union_find.borrow().find_const(insn_id);

                let union_find = &self.union_find;
                self.insns[canonical_id].for_each_operand_mut(|operand| {
                    let canon = union_find.borrow().find_const(*operand);
                    *operand = rewrite_map.get(&canon).copied().unwrap_or(canon);
                });

                // For the binary guards only `left` is registered because their infer_type is
                // type_of(left).
                match &self.insns[canonical_id] {
                    Insn::GuardType      { val:  src, .. }
                    | Insn::GuardBitEquals { val:  src, .. }
                    | Insn::GuardAnyBitSet { val:  src, .. }
                    | Insn::GuardNoBitsSet { val:  src, .. }
                    | Insn::GuardNotNull   { val:  src, .. }
                    | Insn::GuardGreaterEq { left: src, .. }
                    | Insn::GuardLess      { left: src, .. } => {
                        rewrite_map.insert(*src, canonical_id);
                    }
                    _ => {}
                }
            }
            rewrite_maps[block] = Some(rewrite_map);
        }

        crate::stats::trace_compile_phase("infer_types", || self.infer_types());
    }

    fn is_bit_equal(&self, left: InsnId, right: InsnId) -> bool {
        if left == right {
            return true;
        }
        let left_obj = self.type_of(left).ruby_object();
        let right_obj = self.type_of(right).ruby_object();
        if left_obj.is_some() && right_obj.is_some() && left_obj == right_obj {
            return true;
        }
        false
    }

    /// Return true if we can know statically that `left != right`. Return `false` otherwise (if we
    /// either know they are equal or we don't know).
    fn is_bit_not_equal(&self, left: InsnId, right: InsnId) -> bool {
        let left_type = self.type_of(left);
        let right_type = self.type_of(right);
        // Don't consider primitive integer width fiddliness for now; only consider Ruby objects.
        if !left_type.is_subtype(types::RubyValue) || !right_type.is_subtype(types::RubyValue) {
            return false;
        }
        !left_type.could_be(right_type)
    }

    /// Use type information left by `infer_types` to fold away operations that can be evaluated at compile-time.
    ///
    /// It can fold fixnum math, truthiness tests, and branches with constant conditionals.
    fn fold_constants(&mut self) {
        struct StaticSymbolLookup {
            key: VALUE,
            value: Option<VALUE>,
            all_static_symbols: bool,
        }

        unsafe extern "C" fn find_static_symbol_key(key: st_data_t, value: st_data_t, lookup: st_data_t) -> c_int {
            let lookup = unsafe { &mut *(lookup as *mut StaticSymbolLookup) };
            let key = VALUE(key as usize);
            if !key.static_sym_p() {
                lookup.all_static_symbols = false;
                return ST_STOP as c_int;
            }
            if key == lookup.key {
                lookup.value = Some(VALUE(value as usize));
            }
            ST_CONTINUE as c_int
        }

        fn static_symbol_hash_lookup(hash: VALUE, key: VALUE) -> Option<VALUE> {
            if !key.static_sym_p() {
                return None;
            }

            // Compare static Symbols by identity instead of using CRuby's generic
            // lookup, which can call Ruby `hash` and `eql?` methods for other keys.
            // TODO: Rewrite Hash#[] in Ruby using hashing and lookup primitives that ZJIT can specialize,
            // including precomputing a known key's hash when the lookup cannot be folded.
            let mut lookup = StaticSymbolLookup { key, value: None, all_static_symbols: true };
            unsafe {
                rb_hash_stlike_foreach(
                    hash,
                    Some(find_static_symbol_key),
                    (&mut lookup as *mut StaticSymbolLookup) as st_data_t,
                );
            }
            if lookup.all_static_symbols { lookup.value } else { None }
        }

        fn is_power_of_two(d: i64) -> bool {
            d > 0 && (d & (d - 1)) == 0
        }
        // TODO(max): Determine if it's worth it for us to reflow types after each branch
        // simplification. This means that we can have nice cascading optimizations if what used to
        // be a union of two different basic block arguments now has a single value.
        //
        // This would require 1) fixpointing, 2) worklist, or 3) (slightly less powerful) calling a
        // function-level infer_types after each pruned branch.
        for block in self.reverse_post_order() {
            let old_insns = std::mem::take(&mut self.blocks[block].insns);
            let mut new_insns = Vec::with_capacity(old_insns.len());
            let mut unboxed_float_for_value: HashMap<InsnId, InsnId> = HashMap::new();
            for insn_id in old_insns {
                let replacement_id = match self.resolve(insn_id).insn(self) {
                    &Insn::GuardType { val, guard_type, .. } if self.is_a(val, guard_type) => {
                        self.make_equal_to(insn_id, val);
                        // Don't bother re-inferring the type of val; we already know it.
                        continue;
                    }
                    &Insn::RefineType { val, new_type, .. } if self.is_a(val, new_type) => {
                        self.make_equal_to(insn_id, val);
                        // Don't bother re-inferring the type of val; we already know it.
                        continue;
                    }
                    &Insn::UnboxFloat { val } | &Insn::UnboxRubyFloat { val } => {
                        let val = self.chase_insn(val);
                        if self.type_of(val).is_cdouble() {
                            self.make_equal_to(insn_id, val);
                            continue;
                        } else if let Some(float_value) = self.type_of(val).ruby_object().filter(|value| value.flonum_p()) {
                            self.new_insn(Insn::Const { val: Const::CDouble(float_value.as_flonum_f64()) })
                        } else {
                            let boxed_float = match self.resolve(val).insn(self) {
                                &Insn::BoxFloat { val: float_val, .. } => Some(float_val),
                                &Insn::GuardType { val: guarded_val, .. }
                                | &Insn::RefineType { val: guarded_val, .. } => match self.resolve(guarded_val).insn(self) {
                                    &Insn::BoxFloat { val: float_val, .. } => Some(float_val),
                                    _ => None,
                                },
                                _ => None,
                            };

                            if let Some(float_val) = boxed_float {
                                self.make_equal_to(insn_id, float_val);
                                continue;
                            } else if let Some(cached_unbox) = unboxed_float_for_value.get(&val).copied() {
                                self.make_equal_to(insn_id, cached_unbox);
                                continue;
                            } else {
                                unboxed_float_for_value.insert(val, insn_id);
                                insn_id
                            }
                        }
                    }
                    &Insn::FixnumToF64 { val } => {
                        match self.type_of(val).fixnum_value() {
                            Some(n) => self.new_insn(Insn::Const { val: Const::CDouble(n as f64) }),
                            None => insn_id,
                        }
                    }
                    &Insn::BoxFloat { val, .. } => {
                        match self.type_of(val).cdouble_value().and_then(VALUE::flonum_from_f64) {
                            Some(float_value) => self.new_insn(Insn::Const { val: Const::Value(float_value) }),
                            None => insn_id,
                        }
                    }
                    &Insn::F64BinOp { op, left, right } => {
                        match (self.type_of(left).cdouble_value(), self.type_of(right).cdouble_value()) {
                            (Some(l), Some(r)) => {
                                let res = match op {
                                    F64BinOp::Add => l + r,
                                    F64BinOp::Sub => l - r,
                                    F64BinOp::Mul => l * r,
                                    F64BinOp::Div => l / r,
                                };
                                self.new_insn(Insn::Const { val: Const::CDouble(res) })
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::F64UnaryOp { op, val } => {
                        match self.type_of(val).cdouble_value() {
                            Some(v) => match op {
                                F64UnaryOp::Neg => self.new_insn(Insn::Const { val: Const::CDouble(-v) }),
                                F64UnaryOp::Abs => self.new_insn(Insn::Const { val: Const::CDouble(v.abs()) }),
                                F64UnaryOp::Sqrt if v >= 0.0 || v.is_nan() => {
                                    self.new_insn(Insn::Const { val: Const::CDouble(v.sqrt()) })
                                }
                                F64UnaryOp::Sqrt => insn_id,
                            },
                            None => insn_id,
                        }
                    }
                    &Insn::F64BoolCmp { op, left, right } => {
                        match (self.type_of(left).cdouble_value(), self.type_of(right).cdouble_value()) {
                            (Some(l), Some(r)) => {
                                let res = match op {
                                    F64BoolCmpOp::Eq => l == r,
                                    F64BoolCmpOp::Lt => l < r,
                                    F64BoolCmpOp::Le => l <= r,
                                    F64BoolCmpOp::Gt => l > r,
                                    F64BoolCmpOp::Ge => l >= r,
                                };
                                self.new_insn(Insn::Const { val: Const::Value(if res { Qtrue } else { Qfalse }) })
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::F64GuardNonnegative { val, .. } => {
                        if let Some(v) = self.type_of(val).cdouble_value() {
                            if v >= 0.0 || v.is_nan() {
                                continue;
                            }
                        }
                        insn_id
                    }
                    &Insn::LoadField { recv, offset, return_type, .. } if return_type.is_subtype(types::CShape) &&
                            u32::try_from(offset).is_ok() => {
                        let offset = (offset as u32).to_usize();
                        let recv_type = self.type_of(recv);
                        match recv_type.ruby_object() {
                            Some(recv_obj) if recv_obj.is_frozen() => {
                                let recv_ptr: *const u32 = recv_obj.as_ptr();
                                let shape = ShapeId(unsafe { recv_ptr.byte_add(offset).read() });
                                if unsafe { rb_jit_frozen_obj_ivar_layout_stable_p(recv_obj) } {
                                    self.new_insn(Insn::Const { val: Const::CShape(shape) })
                                } else {
                                    insn_id
                                }
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::WriteBarrier { val, .. } if self.is_a(val, types::Immediate) => {
                        // The write barrier does nothing for immediates.
                        continue;
                    }
                    &Insn::ArrayLength { array } => {
                        match self.type_of(array).ruby_object() {
                            Some(array_obj) if array_obj.is_frozen() => {
                                let length = unsafe { rb_jit_array_len(array_obj) };
                                self.new_insn(Insn::Const { val: Const::CInt64(length) })
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::UnboxFixnum { val } => {
                        let recv_type = self.type_of(val);
                        match recv_type.fixnum_value() {
                            Some(val) => self.new_insn(Insn::Const { val: Const::CInt64(val) }),
                            _ => insn_id,
                        }
                    },
                    &Insn::GuardGreaterEq { left, right, state, ref reason } => {
                        let left_num = self.type_of(left).cint64_value();
                        let right_num = self.type_of(right).cint64_value();
                        match (left_num, right_num) {
                            (Some(l), Some(r)) if l >= r => {
                                self.make_equal_to(insn_id, left);
                                continue
                            },
                            (Some(_), Some(_)) => self.new_insn(Insn::SideExit { state, reason: reason.clone(), recompile: None }),
                            _ => insn_id,
                        }
                    },
                    &Insn::GuardLess { left, right, state, ref reason } => {
                        let left_num = self.type_of(left).cint64_value();
                        let right_num = self.type_of(right).cint64_value();
                        match (left_num, right_num) {
                            (Some(l), Some(r)) if l < r => {
                                self.make_equal_to(insn_id, left);
                                continue
                            },
                            (Some(_), Some(_)) => self.new_insn(Insn::SideExit { state, reason: reason.clone(), recompile: None }),
                            _ => insn_id,
                        }
                    },
                    &Insn::GuardBitEquals { val, expected, .. } => {
                        let recv_type = self.type_of(val);
                        if recv_type.has_value(expected) {
                            self.make_equal_to(insn_id, val);
                            continue;
                        } else {
                            insn_id
                        }
                    }
                    &Insn::IsA { val, class } => 'is_a: {
                        let class_type = self.type_of(class);
                        if !class_type.is_subtype(types::Class) {
                            break 'is_a insn_id;
                        }
                        let Some(class_value) = class_type.ruby_object() else {
                            break 'is_a insn_id;
                        };
                        let val_type = self.type_of(val);
                        let the_class = Type::from_class_inexact(class_value);
                        if val_type.is_subtype(the_class) {
                            self.new_insn(Insn::Const { val: Const::Value(Qtrue) })
                        } else if !val_type.could_be(the_class) {
                            self.new_insn(Insn::Const { val: Const::Value(Qfalse) })
                        } else {
                            insn_id
                        }
                    }
                    &Insn::StringEqual { left, right } => {
                        // If both operands resolve to the same SSA value,
                        // String#== is guaranteed to be true.
                        if left == right {
                            self.new_insn(Insn::Const { val: Const::Value(Qtrue) })
                        } else {
                            let left_type = self.type_of(left);
                            let right_type = self.type_of(right);
                            match (left_type.ruby_object(), right_type.ruby_object()) {
                                (Some(left_obj), Some(right_obj))
                                    if left_obj.is_frozen() && right_obj.is_frozen() =>
                                {
                                    // For known frozen Strings, evaluate String#== at compile time.
                                    let val = unsafe { rb_yarv_str_eql_internal(left_obj, right_obj) };
                                    self.new_insn(Insn::Const { val: Const::Value(val) })
                                }
                                _ => insn_id,
                            }
                        }
                    }
                    &Insn::IsBitEqual { left, right } if self.is_bit_equal(left, right) => {
                        self.new_insn(Insn::Const { val: Const::CBool(true) })
                    }
                    &Insn::IsBitEqual { left, right } if self.is_bit_not_equal(left, right) => {
                        self.new_insn(Insn::Const { val: Const::CBool(false) })
                    }
                    &Insn::FixnumAdd { left, right, .. } => {
                        match (self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value()) {
                            (Some(0), _) => { self.make_equal_to(insn_id, right); continue; }
                            (_, Some(0)) => { self.make_equal_to(insn_id, left); continue; }
                            _ => {}
                        }
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| l?.checked_add(r?))
                    }
                    &Insn::FixnumSub { left, right, .. } => {
                        match (self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value()) {
                            (_, Some(0)) => { self.make_equal_to(insn_id, left); continue; }
                            _ => {}
                        }
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| l?.checked_sub(r?))
                    }
                    &Insn::FixnumMult { left, right, .. } => {
                        match (self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value()) {
                            (Some(1), _) => { self.make_equal_to(insn_id, right); continue; }
                            (_, Some(1)) => { self.make_equal_to(insn_id, left); continue; }
                            _ => {}
                        }
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| match (l, r) {
                            (Some(l), Some(r)) => l.checked_mul(r),
                            (Some(0), _) | (_, Some(0)) => Some(0),
                            _ => None,
                        })
                    }
                    &Insn::FixnumDiv { left, right, .. } => {
                        match (self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value()) {
                            (_, Some(1)) => { self.make_equal_to(insn_id, left); continue; }
                            // Strength-reduce division by a power of two to an arithmetic right
                            // shift. Both Ruby's Integer#/ and a sign-extending shift round the
                            // quotient towards negative infinity, so this holds for all fixnums.
                            (None, Some(d)) if is_power_of_two(d) => {
                                let shift_amount = d.trailing_zeros() as u8;
                                let replacement = self.new_insn(Insn::FixnumRShift { left, shift_amount });
                                self.make_equal_to(insn_id, replacement);
                                self.insn_types[replacement] = self.infer_type(replacement);
                                new_insns.push(replacement);
                                continue;
                            }
                            _ => {}
                        }
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| match (l, r) {
                            (Some(l), Some(r)) if l == (RUBY_FIXNUM_MIN as i64) && r == -1 => None, // Avoid Fixnum overflow
                            (Some(_l), Some(r)) if r == 0 => None, // Avoid Divide by zero.
                            (Some(l), Some(r)) => {
                                let l_obj = VALUE::fixnum_from_isize(l as isize);
                                let r_obj = VALUE::fixnum_from_isize(r as isize);
                                Some(unsafe { rb_jit_fix_div_fix(l_obj, r_obj) }.as_fixnum())
                            },
                            _ => None,
                        })
                    }
                    &Insn::FixnumMod { left, right, .. } => {
                        match (self.type_of(left).fixnum_value(), self.type_of(right).fixnum_value()) {
                            // Strength-reduce modulo by a power of two to a bitwise AND. The sign
                            // of Ruby's Integer#% follows the (positive) divisor, so the result is
                            // in [0, d), which matches two's complement AND for all fixnums.
                            (None, Some(d)) if is_power_of_two(d) => {
                                let mask = self.new_insn(Insn::Const { val: Const::Value(VALUE::fixnum_from_isize((d - 1) as isize)) });
                                self.insn_types[mask] = self.infer_type(mask);
                                new_insns.push(mask);
                                let replacement = self.new_insn(Insn::FixnumAnd { left, right: mask });
                                self.make_equal_to(insn_id, replacement);
                                self.insn_types[replacement] = self.infer_type(replacement);
                                new_insns.push(replacement);
                                continue;
                            }
                            _ => {}
                        }
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| match (l, r) {
                            (Some(l), Some(r)) if r != 0 => {
                                let l_obj = VALUE::fixnum_from_isize(l as isize);
                                let r_obj = VALUE::fixnum_from_isize(r as isize);
                                Some(unsafe { rb_jit_fix_mod_fix(l_obj, r_obj) }.as_fixnum())
                            },
                            _ => None,
                        })
                    }
                    &Insn::FixnumXor { left, right, .. } =>
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| Some(l? ^ r?)),
                    &Insn::FixnumAnd { left, right, .. } =>
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| Some(l? & r?)),
                    &Insn::FixnumOr { left, right, .. } =>
                        self.fold_fixnum_bop(insn_id, left, right, |l, r| Some(l? | r?)),
                    &Insn::FixnumEq { left, right, .. } =>
                        self.fold_fixnum_pred(insn_id, left, right, |l, r| Some(l? == r?)),
                    &Insn::FixnumLt { left, right, .. } =>
                        self.fold_fixnum_pred(insn_id, left, right, |l, r| Some(l? < r?)),
                    &Insn::FixnumLe { left, right, .. } =>
                        self.fold_fixnum_pred(insn_id, left, right, |l, r| Some(l? <= r?)),
                    &Insn::FixnumGt { left, right, .. } =>
                        self.fold_fixnum_pred(insn_id, left, right, |l, r| Some(l? > r?)),
                    &Insn::FixnumGe { left, right, .. } =>
                        self.fold_fixnum_pred(insn_id, left, right, |l, r| Some(l? >= r?)),
                    &Insn::ArrayAref { array, index }
                        if self.type_of(array).ruby_object_known()
                            && self.type_of(index).is_subtype(types::CInt64) => {
                        let array_obj = self.type_of(array).ruby_object().unwrap();
                        match (array_obj.is_frozen(), self.type_of(index).cint64_value()) {
                            (true, Some(index)) => {
                                let val = unsafe { rb_yarv_ary_entry_internal(array_obj, index) };
                                self.new_insn(Insn::Const { val: Const::Value(val) })
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::ArrayArefChecked { array, index, .. }
                        if self.type_of(array).ruby_object_known()
                            && self.type_of(index).is_subtype(types::CInt64) => {
                        let array_obj = self.type_of(array).ruby_object().unwrap();
                        let mut val = Qnil;
                        match (array_obj.is_frozen(), self.type_of(index).cint64_value()) {
                            (true, Some(index)) => {
                                // Leaves val as nil when the index is out of bounds.
                                unsafe { rb_zjit_array_aref_with_adjusted_index(array_obj, index, &mut val); };
                                self.new_insn(Insn::Const { val: Const::Value(val) })
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::HashAref { hash, key, .. } => {
                        match (self.type_of(hash).ruby_object(), self.type_of(key).ruby_object()) {
                            (Some(hash_obj), Some(key_obj)) if hash_obj.is_frozen() => {
                                // By limiting to hit lookups in a frozen all-symbols Hash, we fold
                                // while avoiding runtime probing which may involve method calls.
                                match static_symbol_hash_lookup(hash_obj, key_obj) {
                                    Some(val) => self.new_insn(Insn::Const { val: Const::Value(val) }),
                                    None => insn_id,
                                }
                            }
                            _ => insn_id,
                        }
                    }
                    &Insn::AdjustBounds { index, length } => {
                        // If index is known nonnegative, then we don't need to adjust bounds.
                        if self.type_of(index).known_nonnegative() {
                            self.make_equal_to(insn_id, index);
                            // Don't bother re-inferring the type of index; we already know it.
                            continue;
                        } else {
                            // index is negative or unknown.
                            let index_value = self.type_of(index).cint64_value();
                            let length_value = self.type_of(length).cint64_value();
                            match (index_value, length_value) {
                                (Some(index_value), Some(length_value)) => {
                                    // Neither overflow or underflow is possible. index_value must
                                    // be negative to reach here, and length_value must be zero or
                                    // positive. The result of adding them will always be in the
                                    // range [index_value, length_value), so the result stays within
                                    // bounds.
                                    self.new_insn(Insn::Const { val: Const::CInt64(index_value + length_value) })
                                }
                                _ => insn_id
                            }
                        }
                    }
                    &Insn::Test { val } if self.type_of(val).is_known_falsy() => {
                        self.new_insn(Insn::Const { val: Const::CBool(false) })
                    }
                    &Insn::BoolNegate { val } if self.type_of(val).is_known_falsy() => {
                        self.new_insn(Insn::Const { val: Const::Value(Qtrue) })
                    }
                    &Insn::BoolNegate { val } if self.type_of(val).is_known_truthy() => {
                        self.new_insn(Insn::Const { val: Const::Value(Qfalse) })
                    }
                    &Insn::Test { val } if self.type_of(val).is_known_truthy() => {
                        self.new_insn(Insn::Const { val: Const::CBool(true) })
                    }
                    &Insn::Test { val: test_val } => {
                        if let &Insn::BoxBool { val: bool_val } = self.resolve(test_val).insn(self) {
                            self.make_equal_to(insn_id, bool_val);
                            continue;
                        } else {
                            insn_id
                        }
                    }
                    &Insn::BoxBool { val: bool_val } if self.is_a(bool_val, Type::from_cbool(true)) => {
                        self.new_insn(Insn::Const { val: Const::Value(Qtrue) })
                    }
                    &Insn::BoxBool { val: bool_val } if self.is_a(bool_val, Type::from_cbool(false)) => {
                        self.new_insn(Insn::Const { val: Const::Value(Qfalse) })
                    }
                    &Insn::BoxBool { val: bool_val } => {
                        if let &Insn::Test { val: test_val } = self.resolve(bool_val).insn(self) {
                            // If the thing being Test'd is already a BoolExact
                            // (TrueClass|FalseClass), then we don't need to Test+BoxBool and can
                            // just return the test_val.
                            if self.is_a(test_val, types::BoolExact) {
                                self.make_equal_to(insn_id, test_val);
                                continue;
                            }
                            insn_id
                        } else {
                            insn_id
                        }
                    }
                    &Insn::CondBranch { val, ref if_true, .. } if self.is_a(val, Type::from_cbool(true)) => {
                        self.new_insn(Insn::Jump(if_true.clone()))
                    }
                    &Insn::CondBranch { val, ref if_false, .. } if self.is_a(val, Type::from_cbool(false)) => {
                        self.new_insn(Insn::Jump(if_false.clone()))
                    }
                    // Match infer_types implementation of CondBranchHasType.
                    Insn::CondBranchHasType(insn) if self.type_of(insn.val).is_subtype(types::Empty) => {
                        self.new_insn(Insn::Unreachable)
                    }
                    Insn::CondBranchHasType(insn) if self.is_a(insn.val, insn.expected) => {
                        self.new_insn(Insn::Jump(insn.if_true.clone()))
                    }
                    Insn::CondBranchHasType(insn) if !self.type_of(insn.val).could_be(insn.expected) => {
                        self.new_insn(Insn::Jump(insn.if_false.clone()))
                    }
                    Insn::CondBranchTest { val, .. } if self.type_of(*val).is_subtype(types::Empty) => {
                        self.new_insn(Insn::Unreachable)
                    }
                    &Insn::CondBranchTest { val, ref if_true, .. } if self.type_of(val).is_known_truthy() => {
                        self.new_insn(Insn::Jump(if_true.clone()))
                    }
                    &Insn::CondBranchTest { val, ref if_false, .. } if !self.type_of(val).could_be(types::Truthy) => {
                        self.new_insn(Insn::Jump(if_false.clone()))
                    }
                    &Insn::CondBranchTest { val, ref if_true, ref if_false } => {
                        // Testing a boxed CBool is the same as branching on the CBool itself.
                        let (if_true, if_false) = (if_true.clone(), if_false.clone());
                        if let &Insn::BoxBool { val: bool_val } = self.resolve(val).insn(self) {
                            self.new_insn(Insn::CondBranch { val: bool_val, if_true, if_false })
                        } else {
                            insn_id
                        }
                    }
                    _ => insn_id,
                };
                // If we're adding a new instruction, mark the two equivalent in the union-find and
                // do an incremental flow typing of the new instruction.
                if insn_id != replacement_id && self.insns[replacement_id].has_output() {
                    self.make_equal_to(insn_id, replacement_id);
                    self.insn_types[replacement_id] = self.infer_type(replacement_id);
                }
                new_insns.push(replacement_id);
                // If we've just folded an IfTrue into a Jump, for example, don't bother copying
                // over unreachable instructions afterward.
                if self.insns[replacement_id].is_terminator() {
                    break;
                }
            }
            self.blocks[block].insns = new_insns;
        }
    }

    /// Unbox loop-carried Float block parameters into raw `CDouble` parameters so
    /// Float-heavy loops avoid boxing/unboxing across loop backedges.
    fn unbox_loop_float_params(&mut self) {
        let rpo = self.reverse_post_order();
        let rpo_pos: HashMap<BlockId, usize> = rpo.iter().enumerate().map(|(idx, &block)| (block, idx)).collect();
        let mut incoming_by_target: HashMap<BlockId, Vec<(BlockId, Vec<InsnId>)>> = HashMap::new();
        let mut uses_by_value: HashMap<InsnId, Vec<InsnId>> = HashMap::new();

        for &source in &rpo {
            let Some(&terminator_id) = self.blocks[source].insns.last() else { continue };
            match self.resolve(terminator_id).insn(self) {
                Insn::Jump(BranchEdge { target, args }) => {
                    incoming_by_target.entry(*target).or_default().push((source, args.clone()));
                }
                Insn::CondBranch { if_true, if_false, .. }
                | Insn::CondBranchTest { if_true, if_false, .. } => {
                    for edge in [if_true, if_false] {
                        incoming_by_target.entry(edge.target).or_default().push((source, edge.args.clone()));
                    }
                }
                Insn::CondBranchHasType(data) => {
                    for edge in [&data.if_true, &data.if_false] {
                        incoming_by_target.entry(edge.target).or_default().push((source, edge.args.clone()));
                    }
                }
                _ => {}
            }
        }

        // Index all live uses (only instructions reachable in RPO blocks).
        let mut insn_block: HashMap<InsnId, BlockId> = HashMap::new();
        let mut has_dominating_snapshot: HashSet<InsnId> = HashSet::new();
        for &block in &rpo {
            let mut saw_snapshot = false;
            for &id in &self.blocks[block].insns {
                insn_block.insert(id, block);
                if matches!(self.find_ref(id), Insn::Snapshot { .. }) {
                    saw_snapshot = true;
                }
                if saw_snapshot {
                    has_dominating_snapshot.insert(id);
                }
                self.find_ref(id).for_each_operand(|operand| {
                    uses_by_value.entry(self.chase_insn(operand)).or_default().push(id);
                });
            }
        }

        let can_be_raw_on_edge = |this: &Function, arg: InsnId, is_backedge: bool, candidate_set: &HashSet<InsnId>| -> bool {
            let arg = this.chase_insn(arg);
            if candidate_set.contains(&arg) {
                return true;
            }
            if this.type_of(arg).is_cdouble() {
                return true;
            }
            match this.find_ref(arg) {
                Insn::BoxFloat { .. } => true,
                Insn::Const { val: Const::CDouble(_) } => true,
                Insn::Const { val: Const::Value(v) } if v.flonum_p() => true,
                _ if !is_backedge => {
                    // On loop preheader edges we can hoist UnboxFloat / UnboxRubyFloat out of the loop!
                    this.type_of(arg).is_subtype(types::Float)
                }
                _ => false,
            }
        };

        let mut candidate_set = HashSet::new();
        let mut candidates = Vec::new();

        loop {
            let mut changed = false;

            for &target in &rpo {
                let params = self.blocks[target].params.clone();
                for (idx, param) in params.into_iter().enumerate() {
                    if candidate_set.contains(&param) || self.type_of(param).is_cdouble() {
                        continue;
                    }

                    let mut saw_incoming = false;
                    let mut saw_backedge = false;
                    let mut all_incoming_raw = true;
                    for (source, args) in incoming_by_target.get(&target).into_iter().flatten() {
                        saw_incoming = true;
                        let is_backedge = rpo_pos[source] >= rpo_pos[&target];
                        saw_backedge |= is_backedge;
                        all_incoming_raw &= can_be_raw_on_edge(self, args[idx], is_backedge, &candidate_set);
                    }

                    if !saw_incoming || !saw_backedge || !all_incoming_raw {
                        continue;
                    }

                    // Check all uses of `param` (recursively through Flonum/Float GuardType & RefineType).
                    let mut worklist = vec![param];
                    let mut visited = HashSet::new();
                    let mut supported_uses = true;
                    while let Some(val) = worklist.pop() {
                        if !visited.insert(val) {
                            continue;
                        }
                        for &use_id in uses_by_value.get(&val).into_iter().flatten() {
                            match self.resolve(use_id).insn(self) {
                                Insn::Snapshot { .. } => {}
                                Insn::UnboxFloat { val: v } | Insn::UnboxRubyFloat { val: v } if self.chase_insn(*v) == val => {}
                                Insn::GuardType { val: v, guard_type, .. }
                                    if self.chase_insn(*v) == val && guard_type.is_subtype(types::Float) =>
                                {
                                    worklist.push(use_id);
                                }
                                Insn::RefineType { val: v, new_type }
                                    if self.chase_insn(*v) == val && new_type.is_subtype(types::Float) =>
                                {
                                    worklist.push(use_id);
                                }
                                Insn::Return { val: v } if self.chase_insn(*v) == val => {
                                    if !has_dominating_snapshot.contains(&use_id) {
                                        supported_uses = false;
                                    }
                                }
                                Insn::Jump(_)
                                | Insn::CondBranch { .. }
                                | Insn::CondBranchHasType { .. }
                                | Insn::CondBranchTest { .. } => {
                                    // If passed to a non-raw param, we'll need a dominating snapshot to box it.
                                    // Check lazily: allow if this terminator has a dominating snapshot OR
                                    // the target param is also a candidate (verified at rewrite time; be safe
                                    // and require dominating snapshot if not self-looping).
                                    if !has_dominating_snapshot.contains(&use_id) {
                                        // Only safe without a snapshot if every edge using `val` goes to a candidate.
                                        let mut all_to_candidates = true;
                                        match self.resolve(use_id).insn(self) {
                                            Insn::Jump(edge) => {
                                                for (i, &a) in edge.args.iter().enumerate() {
                                                    if self.chase_insn(a) == val {
                                                        let tp = self.blocks[edge.target].params[i];
                                                        all_to_candidates &= tp == param || candidate_set.contains(&tp);
                                                    }
                                                }
                                            }
                                            Insn::CondBranch { if_true, if_false, .. }
                                            | Insn::CondBranchTest { if_true, if_false, .. } => {
                                                for edge in [if_true, if_false] {
                                                    for (i, &a) in edge.args.iter().enumerate() {
                                                        if self.chase_insn(a) == val {
                                                            let tp = self.blocks[edge.target].params[i];
                                                            all_to_candidates &= tp == param || candidate_set.contains(&tp);
                                                        }
                                                    }
                                                }
                                            }
                                            Insn::CondBranchHasType(data) => {
                                                for edge in [&data.if_true, &data.if_false] {
                                                    for (i, &a) in edge.args.iter().enumerate() {
                                                        if self.chase_insn(a) == val {
                                                            let tp = self.blocks[edge.target].params[i];
                                                            all_to_candidates &= tp == param || candidate_set.contains(&tp);
                                                        }
                                                    }
                                                }
                                            }
                                            _ => {}
                                        }
                                        if !all_to_candidates {
                                            supported_uses = false;
                                        }
                                    }
                                }
                                _ => supported_uses = false,
                            }
                            if !supported_uses {
                                break;
                            }
                        }
                        if !supported_uses {
                            break;
                        }
                    }

                    if supported_uses {
                        candidate_set.insert(param);
                        candidates.push((target, idx, param));
                        changed = true;
                    }
                }
            }

            if !changed {
                break;
            }
        }

        if candidates.is_empty() {
            return;
        }

        let mut raw_params: HashMap<InsnId, InsnId> = HashMap::new();
        let mut raw_param_set: HashSet<InsnId> = HashSet::new();
        for (block, idx, old_param) in candidates {
            let raw_param = self.new_insn(Insn::Param);
            self.blocks[block].params[idx] = raw_param;
            raw_params.insert(old_param, raw_param);
            raw_params.insert(raw_param, raw_param);
            raw_param_set.insert(raw_param);
        }

        // Rewrite branch edges: unbox preheader inputs and box values flowing to non-raw params.
        for &block in &rpo {
            let Some(term_idx) = self.blocks[block].insns.len().checked_sub(1) else { continue };
            let last_snapshot = self.blocks[block].insns[..term_idx].iter().rev()
                .find(|&&id| matches!(self.find_ref(id), Insn::Snapshot { .. }))
                .copied();
            let term_id = self.blocks[block].insns[term_idx];
            let mut insertions = Vec::new();
            let mut terminator = self.resolve(term_id).insn(self).clone();

            let rewrite_edge = |this: &mut Function, edge: &mut BranchEdge, insertions: &mut Vec<InsnId>| {
                for (idx, arg) in edge.args.iter_mut().enumerate() {
                    let target_param = this.blocks[edge.target].params[idx];
                    let target_is_raw = raw_param_set.contains(&target_param)
                        || this.type_of(target_param).is_cdouble();

                    if let Some(raw) = this.raw_float_replacement(*arg, &raw_params) {
                        if target_is_raw {
                            *arg = raw;
                        } else {
                            let state = last_snapshot.expect("boxing raw float on edge requires dominating Snapshot");
                            let boxed = this.new_insn(Insn::BoxFloat { val: raw, state });
                            insertions.push(boxed);
                            *arg = boxed;
                        }
                        continue;
                    }

                    if !target_is_raw {
                        continue;
                    }

                    let chased = this.chase_insn(*arg);
                    if this.type_of(chased).is_cdouble() {
                        *arg = chased;
                        continue;
                    }
                    match this.resolve(chased).insn(this) {
                        &Insn::BoxFloat { val, .. } => {
                            *arg = val;
                        }
                        &Insn::Const { val: Const::Value(value) } if value.flonum_p() => {
                            let raw_const = this.new_insn(Insn::Const { val: Const::CDouble(value.as_flonum_f64()) });
                            insertions.push(raw_const);
                            *arg = raw_const;
                        }
                        _ => {
                            let unbox = if this.type_of(chased).is_subtype(types::Flonum) {
                                this.new_insn(Insn::UnboxFloat { val: chased })
                            } else {
                                this.new_insn(Insn::UnboxRubyFloat { val: chased })
                            };
                            insertions.push(unbox);
                            *arg = unbox;
                        }
                    }
                }
            };

            match &mut terminator {
                Insn::Jump(edge) => rewrite_edge(self, edge, &mut insertions),
                Insn::CondBranch { if_true, if_false, .. }
                | Insn::CondBranchTest { if_true, if_false, .. } => {
                    rewrite_edge(self, if_true, &mut insertions);
                    rewrite_edge(self, if_false, &mut insertions);
                }
                Insn::CondBranchHasType(data) => {
                    rewrite_edge(self, &mut data.if_true, &mut insertions);
                    rewrite_edge(self, &mut data.if_false, &mut insertions);
                }
                _ => {}
            }
            self.blocks[block].insns.splice(term_idx..term_idx, insertions);
            self.insns[term_id] = terminator;
        }

        // Rewrite uses of unboxed params across all blocks.
        for &block in &rpo {
            let mut last_snapshot = None;
            let old_insns = std::mem::take(&mut self.blocks[block].insns);
            let mut new_insns = Vec::with_capacity(old_insns.len());

            for insn_id in old_insns {
                let insn = self.resolve(insn_id).insn(self).clone();
                let replacement = match insn {
                    Insn::Snapshot { mut state } => {
                        for val in state.stack.iter_mut().chain(state.locals.iter_mut()) {
                            if let Some(raw) = self.raw_float_replacement(*val, &raw_params) {
                                *val = raw;
                            }
                        }
                        self.insns[insn_id] = Insn::Snapshot { state };
                        last_snapshot = Some(insn_id);
                        None
                    }
                    Insn::GuardType { val, guard_type, .. } if guard_type.is_subtype(types::Float) => {
                        self.raw_float_replacement(val, &raw_params)
                    }
                    Insn::RefineType { val, new_type } if new_type.is_subtype(types::Float) => {
                        self.raw_float_replacement(val, &raw_params)
                    }
                    Insn::UnboxFloat { val } | Insn::UnboxRubyFloat { val } => {
                        self.raw_float_replacement(val, &raw_params)
                    }
                    Insn::Return { val } => {
                        if let Some(raw) = self.raw_float_replacement(val, &raw_params) {
                            let state = last_snapshot.expect("Return of raw float param should have a dominating Snapshot");
                            let boxed = self.new_insn(Insn::BoxFloat { val: raw, state });
                            new_insns.push(boxed);
                            self.insns[insn_id] = Insn::Return { val: boxed };
                        }
                        None
                    }
                    _ => None,
                };

                if let Some(raw) = replacement {
                    self.make_equal_to(insn_id, raw);
                } else {
                    new_insns.push(insn_id);
                }
            }

            self.blocks[block].insns = new_insns;
        }

        // Re-infer types so raw `Insn::Param` instructions automatically get `types::CDouble`.
        self.infer_types();
    }

    fn raw_float_replacement(&self, val: InsnId, raw_params: &HashMap<InsnId, InsnId>) -> Option<InsnId> {
        let chased = self.chase_insn(val);
        raw_params.get(&val).copied()
            .or_else(|| raw_params.get(&chased).copied())
            .or_else(|| match self.find_ref(chased) {
                &Insn::GuardType { val, guard_type, .. } if guard_type.is_subtype(types::Float) => {
                    self.raw_float_replacement(val, raw_params)
                }
                &Insn::RefineType { val, new_type } if new_type.is_subtype(types::Float) => {
                    self.raw_float_replacement(val, raw_params)
                }
                _ => None,
            })
    }

    /// Remove instructions that do not have side effects and are not referenced by any other
    /// instruction.
    fn eliminate_dead_code(&mut self) {
        let rpo = self.reverse_post_order();
        // Sink BoxFloat out of Snapshot FrameStates: side exits and lazy stack maps can
        // materialize raw CDouble values via StackMapEntry::F64, allowing DCE to delete
        // intermediate BoxFloats that are only kept alive by FrameStates.
        for &block_id in &rpo {
            let block_insns = self.blocks[block_id].insns.clone();
            for insn_id in block_insns {
                if !matches!(self.insns[insn_id], Insn::Snapshot { .. }) {
                    continue;
                }
                let mut new_stack = None;
                let mut new_locals = None;
                if let Insn::Snapshot { ref state } = self.insns[insn_id] {
                    for (idx, &slot) in state.stack.iter().enumerate() {
                        if let &Insn::BoxFloat { val, .. } = self.find_ref(slot) {
                            let vec = new_stack.get_or_insert_with(|| state.stack.clone());
                            vec[idx] = val;
                        }
                    }
                    for (idx, &slot) in state.locals.iter().enumerate() {
                        if let &Insn::BoxFloat { val, .. } = self.find_ref(slot) {
                            let vec = new_locals.get_or_insert_with(|| state.locals.clone());
                            vec[idx] = val;
                        }
                    }
                }
                if new_stack.is_some() || new_locals.is_some() {
                    if let Insn::Snapshot { ref mut state } = self.insns[insn_id] {
                        if let Some(stack) = new_stack {
                            state.stack = stack;
                        }
                        if let Some(locals) = new_locals {
                            state.locals = locals;
                        }
                    }
                }
            }
        }
        let mut worklist = VecDeque::new();
        // Find all of the instructions that have side effects, are control instructions, or are
        // otherwise necessary to keep around
        for block_id in &rpo {
            for insn_id in &self.blocks[*block_id].insns {
                if !&self.insns[*insn_id].is_elidable() {
                    worklist.push_back(*insn_id);
                }
            }
        }
        let mut necessary = InsnSet::with_capacity(self.insns.len());
        // Now recursively traverse their data dependencies and mark those as necessary
        while let Some(insn_id) = worklist.pop_front() {
            if !necessary.insert(insn_id) { continue; }
            let insn_id = self.union_find.borrow().find_const(insn_id);
            self.insns[insn_id].for_each_operand(|operand| {
                worklist.push_back(self.union_find.borrow().find_const(operand));
            });
        }
        // Now remove all unnecessary instructions
        for block_id in &rpo {
            self.blocks[*block_id].insns.retain(|&insn_id| necessary.get(insn_id));
        }
    }

    fn absorb_dst_block(&mut self, num_in_edges: &[u32], block: BlockId) -> bool {
        let Some(&terminator_id) = self.blocks[block].insns.last()
            else { return false };
        let &mut Insn::Jump(ref mut edge) = self.resolve(terminator_id).insn_mut(self)
            else { return false };
        if edge.target == block {
            // Can't absorb self
            return false;
        }
        if num_in_edges[edge.target] != 1 {
            // Can't absorb block if it's the target of more than one branch
            return false;
        }
        // Link up params with block args
        let args = std::mem::take(&mut edge.args);
        let target = edge.target;
        // Drop the borrow of edge, which drops the borrow of self, which allows us to mutate self
        // again.
        let _ = edge;
        let params = std::mem::take(&mut self.blocks[target].params);
        assert_eq!(args.len(), params.len());
        for (arg, param) in args.iter().zip(params) {
            self.make_equal_to(param, *arg);
        }
        // Remove branch instruction
        self.blocks[block].insns.pop();
        // Move target instructions into block
        let target_insns = std::mem::take(&mut self.blocks[target].insns);
        self.blocks[block].insns.extend(target_insns);
        true
    }

    /// Clean up linked lists of blocks A -> B -> C into A (with B's and C's instructions).
    fn clean_cfg(&mut self) {
        // num_in_edges is invariant throughout cleaning the CFG:
        // * we don't allocate new blocks
        // * blocks that get absorbed are not in RPO anymore
        // * blocks pointed to by blocks that get absorbed retain the same number of in-edges
        let mut num_in_edges = vec![0; self.blocks.len()];
        for block in self.reverse_post_order() {
            for target in self.successors(block) {
                num_in_edges[target] += 1;
            }
        }
        let mut changed = false;
        loop {
            let mut iter_changed = false;
            for block in self.reverse_post_order() {
                // Ignore transient empty blocks
                if self.blocks[block].insns.is_empty() { continue; }
                loop {
                    let absorbed = self.absorb_dst_block(&num_in_edges, block);
                    if !absorbed { break; }
                    iter_changed = true;
                }
            }
            if !iter_changed { break; }
            changed = true;
        }
        if changed {
            crate::stats::trace_compile_phase("infer_types", || self.infer_types());
        }
    }

    /// Remove duplicate PatchPoint instructions within each basic block and
    /// hoist the remaining ones to the start of their *span*.
    ///
    /// A PatchPoint is emitted right before the code that relies on its
    /// Invariant, but it checks nothing at run time. So, it is just as correct
    /// at any earlier point that has a valid FrameState, as long as nothing in
    /// between may invalidate an Invariant.
    ///
    /// A span starts at a PatchPoint and ends at the next instruction that may
    /// invalidate an Invariant. Within a span:
    ///
    /// * Two PatchPoints that assert the same Invariant are redundant, so only
    ///   the first is kept.
    /// * Every other PatchPoint moves next to the first one and adopts its
    ///   FrameState, which describes the interpreter state at that point.
    ///
    /// A PushInlineFrame outside a span marks the start of a new span as well.
    /// That span uses the inline frame's `exit_state`, so PatchPoints land just
    /// before the inline frame push.
    ///
    /// Hoisting frees the values that only a PatchPoint's old FrameState kept
    /// alive. For a PatchPoint in an inlined callee, it also lets
    /// [`Function::eliminate_empty_inline_frames`] remove the frame.
    fn optimize_patch_points(&mut self) {
        // PatchPoints can't be deduplicated or hoisted across an instruction that may break the
        // Invariants they assert (e.g., by calling arbitrary code).
        fn may_invalidate_invariants(insn: &Insn) -> bool {
            insn.effects_of().write_bits().overlaps(abstract_heaps::PatchPoint)
        }

        // The instructions that follow the current span's PatchPoints.
        let mut non_patch_points: Vec<InsnId> = Vec::new();

        for block_id in self.reverse_post_order() {
            let mut seen = HashSet::new();
            // The FrameState that the current span's PatchPoints exit with (None when outside a span).
            let mut span_state: Option<InsnId> = None;
            let insns = std::mem::take(&mut self.blocks[block_id].insns);
            let mut new_insns = Vec::with_capacity(insns.len());
            for insn_id in insns {
                // Nothing here depends on what an operand refers to, so only resolve the instruction.
                let resolved_id = self.find_id(insn_id);
                match &mut self.insns[resolved_id] {
                    Insn::PatchPoint { invariant, state } => {
                        if !seen.insert(*invariant) {
                            continue;
                        }
                        *state = *span_state.get_or_insert(*state);
                        new_insns.push(insn_id);
                    }
                    Insn::PushInlineFrame { exit_state, .. } if span_state.is_none() => {
                        // TODO (nirvdrum 2026-12-04) Exiting with `exit_state` makes the interpreter
                        // redo the send, including any argument preparation that already ran. Once
                        // a side exit inside an inlined callee no longer depends on this frame
                        // push, start the span after the push with the callee's entry state.
                        span_state = Some(*exit_state);
                        non_patch_points.push(insn_id);
                    }
                    insn if may_invalidate_invariants(insn) => {
                        // End the span and complete the hoist by moving its non-PatchPoint
                        // instructions after the PatchPoint group.
                        seen.clear();
                        span_state = None;
                        new_insns.append(&mut non_patch_points);
                        new_insns.push(insn_id);
                    }
                    _ if span_state.is_some() => non_patch_points.push(insn_id),
                    _ => new_insns.push(insn_id),
                }
            }
            new_insns.append(&mut non_patch_points);
            self.blocks[block_id].insns = new_insns;
        }
    }

    /// Remove duplicate CheckInterrupts instructions within each basic block.
    /// Only the last CheckInterrupts in a block is needed unless an intervening
    /// instruction writes to InterruptFlag (e.g. a call), which resets tracking.
    fn remove_duplicate_check_interrupts(&mut self) {
        for block_id in self.reverse_post_order() {
            let mut seen = false;
            let insns = std::mem::take(&mut self.blocks[block_id].insns);
            let mut new_insns = Vec::with_capacity(insns.len());
            for insn_id in insns.into_iter().rev() {
                let insn = &self.insns[insn_id];
                if matches!(insn, Insn::CheckInterrupts { .. }) {
                    if seen { continue; }
                    seen = true;
                } else if insn.effects_of().write_bits().overlaps(abstract_heaps::InterruptFlag) {
                    seen = false;
                }
                new_insns.push(insn_id);
            }
            new_insns.reverse();
            self.blocks[block_id].insns = new_insns;
        }
    }

    /// Whether `insn` may stay between a PushInlineFrame/PopInlineFrame pair
    /// that gets elided, i.e. whether it can neither take a side exit nor
    /// observe the frame:
    /// * Its effects must be confined to the Stats heap, so it doesn't read
    ///   or write anything observable (in particular Frame and Control).
    ///   Stats counters only bump a global counter, so allowing them keeps
    ///   this pass enabled when --zjit-stats inserts IncrCounter between
    ///   every PushInlineFrame/PopInlineFrame.
    /// * It must not reference a FrameState `Snapshot` operand: a side exit
    ///   materializes the enclosing inlined frame, and effects don't model
    ///   deopt for otherwise pure instructions like `FixnumAdd`.
    ///   (`Snapshot` instructions themselves are exempt: they are inert data
    ///   that cannot side-exit, so they should not prevent elision.)
    /// * `LoadSP` reads the frame-dependent SP register despite having empty
    ///   effects, so it's excluded explicitly.
    fn can_elide_enclosing_frame(&self, insn: &Insn) -> bool {
        // A `Snapshot` only matters as the deopt state of an instruction
        // that can side-exit. It shouldn't prevent elision on its own.
        // Side-exiting instructions will block elision when they're scanned.
        // TODO (nirvdrum 2026-09-02) Replace this specific instruction check with a check of the instruction's effects.
        if matches!(insn, Insn::Snapshot { .. }) {
            return true;
        }
        // TODO: Model LoadSP as reading from the control frame and drop this
        // special case.
        if matches!(insn, Insn::LoadSP) {
            return false;
        }
        let effects = insn.effects_of();
        if !(abstract_heaps::Stats.includes(effects.read_bits()) && abstract_heaps::Stats.includes(effects.write_bits())) {
            return false;
        }
        // TODO: Model the possibility of taking a side exit as a subeffect of
        // Control so that the effect check above subsumes this operand scan.
        let mut references_snapshot = false;
        insn.for_each_operand(|opnd| {
            let opnd = self.union_find.borrow().find_const(opnd);
            if matches!(&self.insns[opnd], Insn::Snapshot { .. }) {
                references_snapshot = true;
            }
        });
        !references_snapshot
    }

    /// Remove PushInlineFrame/PopInlineFrame pairs whose inlined body has been
    /// optimized away entirely.
    ///
    /// When an inlined callee folds to a constant (e.g. a method body guarded by a
    /// constant that is false), earlier passes can leave a PushInlineFrame that is
    /// immediately followed by its matching PopInlineFrame, with only instructions
    /// that neither take a side exit nor observe the frame in between (see
    /// [`Function::can_elide_enclosing_frame`]). Such a frame is unobservable:
    /// nothing between the push and the pop can take a side exit, allocate, raise,
    /// or
    /// walk the frame chain, so pushing and popping the frame is pure overhead.
    /// This pass deletes both instructions of each such pair.
    ///
    /// Pairs are matched per basic block with a stack so that nested pairs are
    /// handled: an inner elided pair doesn't prevent the outer pair from being
    /// elided, while an inner pair that must be kept also keeps the outer one
    /// (the kept push/pop observe and modify the frame chain). A PushInlineFrame
    /// whose PopInlineFrame lives in another block is left untouched.
    fn eliminate_empty_inline_frames(&mut self) {
        /// A PushInlineFrame whose matching PopInlineFrame hasn't been seen yet.
        struct PendingPush {
            /// The PushInlineFrame's instruction ID.
            push_id: InsnId,
            /// Whether an instruction that may take a side exit or observe the
            /// frame has been seen since the push. If so, the pair must be kept.
            frame_observed: bool,
        }

        for block_id in self.reverse_post_order() {
            // First, find the (PushInlineFrame, PopInlineFrame) pairs to elide.
            let mut elided_pairs: Vec<(InsnId, InsnId)> = Vec::new();
            let mut pending_pushes: Vec<PendingPush> = Vec::new();
            for &insn_id in &self.blocks[block_id].insns {
                match self.find_ref(insn_id) {
                    Insn::PushInlineFrame { .. } => {
                        pending_pushes.push(PendingPush { push_id: insn_id, frame_observed: false });
                    }
                    Insn::PopInlineFrame { .. } => {
                        match pending_pushes.pop() {
                            Some(PendingPush { push_id, frame_observed: false }) => {
                                // Empty pair: elide both the push and this pop.
                                elided_pairs.push((push_id, insn_id));
                            }
                            Some(PendingPush { frame_observed: true, .. }) => {
                                // Keep the pair. It observes the frame chain, so the
                                // enclosing pair (if any) must be kept too.
                                if let Some(outer) = pending_pushes.last_mut() {
                                    outer.frame_observed = true;
                                }
                            }
                            None => {
                                // The matching push is in another block; leave it alone.
                            }
                        }
                    }
                    insn => {
                        if !pending_pushes.is_empty() && !self.can_elide_enclosing_frame(insn) {
                            // The instruction may take a side exit or observe the frame,
                            // so the innermost pending pair must be kept. Enclosing pairs
                            // don't need to be marked here: a kept pair marks its
                            // enclosing pair when its PopInlineFrame is reached, so the
                            // flag propagates outward one pop at a time.
                            pending_pushes.last_mut().unwrap().frame_observed = true;
                        }
                    }
                }
            }
            if elided_pairs.is_empty() {
                continue;
            }

            // Elide each pair: drop the pop, and drop the push as well, except
            // that with --zjit-stats it's replaced with a counter of how many
            // times execution passes an elided pair at run-time.
            let mut rewrites: HashMap<InsnId, Option<InsnId>> = HashMap::new();
            for (push_id, pop_id) in elided_pairs {
                let replacement = get_option!(stats)
                    .then(|| self.new_insn(Insn::IncrCounter(Counter::empty_inline_frame_count)));
                rewrites.insert(push_id, replacement);
                rewrites.insert(pop_id, None);
            }
            self.blocks[block_id].insns.retain_mut(|insn_id| {
                match rewrites.get(insn_id) {
                    Some(Some(replacement)) => {
                        *insn_id = *replacement;
                        true
                    }
                    Some(None) => false,
                    None => true,
                }
            });
        }
    }

    /// Return `(stack_growth_slots, state)` if `insn` pushes a VM control frame.
    fn frame_push_stack_growth(&self, insn: &Insn) -> Option<(usize, InsnId)> {
        match insn {
            &Insn::PushInlineFrame { iseq, state, .. } => {
                let local_size = unsafe { get_iseq_body_local_table_size(iseq) }.to_usize();
                let slots = self.frame_state_ref(state).stack_size()
                    + local_size
                    + unsafe { get_iseq_body_stack_max(iseq) }.to_usize();
                Some((slots, state))
            }
            Insn::CCallWithFrame(data) => {
                Some((self.frame_state_ref(data.state).stack_size(), data.state))
            }
            Insn::CCallVariadic(data) => {
                Some((self.frame_state_ref(data.state).stack_size(), data.state))
            }
            Insn::SendDirect(data) => {
                let forwarded_argc = if unsafe { data.iseq.params().flags.forwardable() } { data.args.len() } else { 0 };
                let local_size = unsafe { get_iseq_body_local_table_size(data.iseq) }.to_usize() + forwarded_argc;
                let slots = self.frame_state_ref(data.state).stack_size()
                    + local_size
                    + unsafe { get_iseq_body_stack_max(data.iseq) }.to_usize();
                Some((slots, data.state))
            }
            &Insn::InvokeBlockIseqDirect { iseq, state, .. } => {
                let local_size = unsafe { get_iseq_body_local_table_size(iseq) }.to_usize();
                let slots = self.frame_state_ref(state).stack_size()
                    + local_size
                    + unsafe { get_iseq_body_stack_max(iseq) }.to_usize();
                Some((slots, state))
            }
            _ => None,
        }
    }

    /// Return total `(frames, slots)` required from the top-level frame, including inlined frames.
    fn total_stack_growth(&self, slots: usize, state: InsnId) -> (usize, usize) {
        let mut current = self.frame_state_ref(state);
        let total_frames = 1 + current.depth;
        let mut total_slots = slots;
        while let Some(caller) = current.caller() {
            let caller_state = self.frame_state_ref(caller);
            let local_size = unsafe { get_iseq_body_local_table_size(current.iseq) }.to_usize();
            total_slots += caller_state.stack_size()
                + usize::from(caller_state.inlined_frame_has_receiver())
                + local_size
                + VM_ENV_DATA_SIZE.to_usize();
            current = caller_state;
        }
        debug_assert_eq!(current.depth, 0);
        (total_frames, total_slots)
    }

    /// Return the peak VM stack overflow margin in bytes across all reachable frame pushes,
    /// or 0 for leaf functions that push no VM control frames.
    pub fn max_stack_overflow_bytes(&self) -> usize {
        let mut max_bytes = 0;
        for block_id in self.reverse_post_order() {
            for &insn_id in &self.blocks[block_id].insns {
                if let Some((slots, state)) = self.frame_push_stack_growth(self.find_ref(insn_id)) {
                    let (frames, total_slots) = self.total_stack_growth(slots, state);
                    // CHECK_VM_STACK_OVERFLOW0 adds one extra control frame margin with `&bounds[1]`.
                    let bytes = (frames + 1) * ControlFrame::SIZE + total_slots * SIZEOF_VALUE;
                    max_bytes = max_bytes.max(bytes);
                }
            }
        }
        max_bytes
    }

    /// Return a list that has entry_block and then jit_entry_blocks
    fn entry_blocks(&self) -> Vec<BlockId> {
        let mut entry_blocks = self.jit_entry_blocks.clone();
        entry_blocks.insert(0, self.entry_block);
        entry_blocks
    }

    pub fn jit_entry_state(&self, jit_entry_idx: usize) -> &FrameState {
        &self.jit_entry_states[jit_entry_idx]
    }

    pub fn is_entry_block(&self, block_id: BlockId) -> bool {
        self.entry_block == block_id || self.jit_entry_blocks.contains(&block_id)
    }

    /// Populate the entries superblock with an Entries instruction targeting all entry blocks.
    /// Must be called after all entry blocks have been created.
    fn seal_entries(&mut self) {
        let targets = self.entry_blocks();
        self.push_insn(self.entries_block, Insn::Entries { targets });
    }

    /// Return a traversal of the `Function`'s `BlockId`s in reverse post-order.
    pub fn reverse_post_order(&self) -> Vec<BlockId> {
        self.reverse_post_order_from(self.entries_block, None)
    }

    fn reverse_post_order_from(&self, start: BlockId, stop: Option<BlockId>) -> Vec<BlockId> {
        #[derive(PartialEq)]
        enum Action {
            VisitEdges,
            VisitSelf,
        }
        let mut result = vec![];
        let mut seen = BlockSet::with_capacity(self.blocks.len());
        if let Some(stop) = stop {
            seen.insert(stop);
        }
        let mut stack = vec![(start, Action::VisitEdges)];
        while let Some((block, action)) = stack.pop() {
            if action == Action::VisitSelf {
                result.push(block);
                continue;
            }
            if !seen.insert(block) { continue; }
            stack.push((block, Action::VisitSelf));
            for target in self.successors(block) {
                stack.push((target, Action::VisitEdges));
            }
        }
        result.reverse();
        result
    }

    fn assert_validates(&self) {
        if let Err(err) = self.validate() {
            eprintln!("Function failed validation.");
            eprintln!("Err: {err:?}");
            eprintln!("{}", FunctionPrinter::with_snapshot(self));
            panic!("Aborting...");
        }
    }

    /// Helper function to make an Iongraph JSON "instruction".
    /// `uses`, `memInputs` and `attributes` are left empty for now, but may be populated
    /// in the future.
    fn make_iongraph_instr(id: InsnId, inputs: Vec<Json>, opcode: &str, ty: &str) -> Json {
        Json::object()
            // Add an offset of 0x1000 to avoid the `ptr` being 0x0, which iongraph rejects.
            .insert("ptr", id.0 + 0x1000)
            .insert("id", id.0)
            .insert("opcode", opcode)
            .insert("attributes", Json::empty_array())
            .insert("inputs", Json::Array(inputs))
            .insert("uses", Json::empty_array())
            .insert("memInputs", Json::empty_array())
            .insert("type", ty)
            .build()
    }

    /// Helper function to make an Iongraph JSON "block".
    fn make_iongraph_block(id: BlockId, predecessors: &[BlockId], successors: &[BlockId], instructions: Vec<Json>, attributes: Vec<&str>, loop_depth: u32) -> Json {
        Json::object()
            // Add an offset of 0x1000 to avoid the `ptr` being 0x0, which iongraph rejects.
            .insert("ptr", id.0 + 0x1000)
            .insert("id", id.0)
            .insert("loopDepth", loop_depth)
            .insert("attributes", Json::array(attributes))
            .insert("predecessors", Json::array(predecessors.iter().map(|x| usize::from(*x)).collect::<Vec<usize>>()))
            .insert("successors", Json::array(successors.iter().map(|x| usize::from(*x)).collect::<Vec<usize>>()))
            .insert("instructions", Json::array(instructions))
            .build()
    }

    /// Helper function to make an Iongraph JSON "function".
    /// Note that `lir` is unpopulated right now as ZJIT doesn't use its functionality.
    fn make_iongraph_function(pass_name: &str, hir_blocks: Vec<Json>) -> Json {
        Json::object()
            .insert("name", pass_name)
            .insert("mir", Json::object()
                .insert("blocks", Json::array(hir_blocks))
                .build()
            )
            .insert("lir", Json::object()
                .insert("blocks", Json::empty_array())
                .build()
            )
            .build()
    }

    /// Generate an iongraph JSON pass representation for this function.
    pub fn to_iongraph_pass(&self, pass_name: &str) -> Json {
        let mut ptr_map = PtrPrintMap::identity();
        if cfg!(test) {
            ptr_map.map_ptrs = true;
        }

        let mut hir_blocks = Vec::new();
        let dominators = Dominators::new(self);
        let cfi = &dominators.cfi;
        let loop_info = LoopInfo::new(&dominators);

        // Push each block from the iteration in reverse post order to `hir_blocks`.
        for block_id in self.reverse_post_order() {
            // Create the block with instructions.
            let block = &self.blocks[block_id];
            let predecessors = cfi.predecessors(block_id);
            let successors = cfi.successors(block_id);
            let mut instructions = Vec::new();

            // Process all instructions (parameters and body instructions).
            // Parameters are currently guaranteed to be Parameter instructions, but in the future
            // they might be refined to other instruction kinds by the optimizer.
            for insn_id in block.params.iter().chain(block.insns.iter()) {
                let insn_id = self.union_find.borrow().find_const(*insn_id);
                let insn = self.find(insn_id);

                // Snapshots are not serialized, so skip them.
                if matches!(insn, Insn::Snapshot {..}) {
                    continue;
                }

                // Instructions with no output or an empty type should have an empty type field.
                let type_str = if insn.has_output() {
                    let insn_type = self.type_of(insn_id);
                    if insn_type.is_subtype(types::Empty) {
                        String::new()
                    } else {
                        insn_type.print(&ptr_map).to_string()
                    }
                } else {
                    String::new()
                };


                let opcode = insn.print(&ptr_map, Some(&FunctionPrinter::without_snapshot(self))).to_string();

                // Collect inputs for a given instruction.
                let mut inputs = Vec::new();
                insn.for_each_operand(|id| inputs.push(id.0.into()));
                let inputs: Vec<Json> = inputs;

                instructions.push(
                    Self::make_iongraph_instr(
                        insn_id,
                        inputs,
                        &opcode,
                        &type_str
                    )
                );
            }

            let mut attributes = vec![];
            if loop_info.is_back_edge_source(block_id) {
                attributes.push("backedge");
            }
            if loop_info.is_loop_header(block_id) {
                attributes.push("loopheader");
            }
            let loop_depth = loop_info.loop_depth(block_id);

            hir_blocks.push(Self::make_iongraph_block(
                block_id,
                predecessors,
                successors,
                instructions,
                attributes,
                loop_depth,
            ));
        }

        Self::make_iongraph_function(pass_name, hir_blocks)
    }

    /// Run all the optimization passes we have.
    pub fn optimize(&mut self) {
        let mut passes: Vec<Json> = Vec::new();
        let should_dump = get_option!(dump_hir_iongraph);

        macro_rules! counter_for {
            // Bucket all strength reduction together
            (type_specialize) => { Counter::compile_hir_strength_reduce_time_ns };
            (convert_no_profile_sends) => { Counter::compile_hir_strength_reduce_time_ns };
            (unbox_loop_float_params) => { Counter::compile_hir_strength_reduce_time_ns };
            // End strength reduction bucket
            (inline_methods) => { Counter::compile_hir_inline_methods_time_ns };
            (remove_trivial_block_params) => { Counter::compile_hir_remove_trivial_block_params_time_ns };
            (optimize_load_store) => { Counter::compile_hir_optimize_load_store_time_ns };
            (canonicalize) => { Counter::compile_hir_canonicalize_time_ns };
            (fold_constants) => { Counter::compile_hir_fold_constants_time_ns };
            (clean_cfg) => { Counter::compile_hir_clean_cfg_time_ns };
            (optimize_patch_points) => { Counter::compile_hir_optimize_patch_points_time_ns };
            (remove_duplicate_check_interrupts) => { Counter::compile_hir_remove_duplicate_check_interrupts_time_ns };
            (eliminate_empty_inline_frames) => { Counter::compile_hir_eliminate_empty_inline_frames_time_ns };
            (eliminate_dead_code) => { Counter::compile_hir_eliminate_dead_code_time_ns };
            ($name:ident) => { unimplemented!("Counter for pass {}", stringify!($name)) };
        }

        macro_rules! run_pass {
            ($name:ident) => {{
                let counter = counter_for!($name);
                let result = crate::stats::trace_compile_phase(stringify!($name), ||
                    crate::stats::with_time_stat(counter, || self.$name())
                );
                #[cfg(debug_assertions)] crate::stats::trace_compile_phase("validate", || self.assert_validates());
                if should_dump {
                    passes.push(
                        self.to_iongraph_pass(stringify!($name))
                    );
                }

                result
            }};
        }

        if should_dump {
            passes.push(self.to_iongraph_pass("unoptimized"));
        }

        // The optimization pipeline runs in a fixed-point loop so that inlining and
        // type specialization can feed each other: an iteration inlines direct calls and
        // the next one specializes the freshly inlined code, which in turn can expose
        // calls that only became monomorphic after that specialization. Inlining naturally
        // stops when it reaches a fixed point, while inline_max_iterations sets an upper bound
        // on inlining passes. If we reach the max, we run the loop one more time with inlining
        // disabled in order to optimize the results of the last inlining operation.
        let inline_max_iterations = get_option!(inline_max_iterations);
        let mut has_ever_inlined = false;
        for iteration in 0..=inline_max_iterations {
            // Function is assumed to have types inferred already
            run_pass!(type_specialize);
            // Cap inlining at inline_max_iterations passes; the trailing iteration (see above)
            // runs the rest of the pipeline with inlining off.
            let did_inline = if iteration < inline_max_iterations {
                run_pass!(inline_methods)
            } else {
                false
            };
            has_ever_inlined |= did_inline;
            run_pass!(convert_no_profile_sends);
            run_pass!(remove_trivial_block_params);
            run_pass!(optimize_load_store);
            run_pass!(canonicalize);
            run_pass!(fold_constants);
            run_pass!(clean_cfg);
            run_pass!(optimize_patch_points);
            run_pass!(remove_duplicate_check_interrupts);
            run_pass!(unbox_loop_float_params);
            if has_ever_inlined {
                run_pass!(eliminate_empty_inline_frames);
            }
            run_pass!(eliminate_dead_code);

            if !did_inline {
                break;
            }
        }

        if should_dump {
            let iseq_name = iseq_get_location(self.iseq, 0);
            self.dump_iongraph(&iseq_name, passes);
        }
    }

    /// Dump HIR passed to codegen if specified by options.
    pub fn dump_hir(&self) {
        // Dump HIR after optimization
        match get_option!(dump_hir_opt) {
            Some(DumpHIR::WithoutSnapshot) => print_hir_dump("Optimized HIR", &FunctionPrinter::without_snapshot(self)),
            Some(DumpHIR::All) => print_hir_dump("Optimized HIR", &FunctionPrinter::with_snapshot(self)),
            Some(DumpHIR::Debug) => print_hir_dump("Optimized HIR", &format_args!("{:#?}", self)),
            None => {},
        }
    }

    pub fn dump_iongraph(&self, function_name: &str, passes: Vec<Json>) {
        fn sanitize_for_filename(name: &str) -> String {
            name.chars()
                .map(|c| {
                    if c.is_ascii_alphanumeric() || c == '_' || c == '-' {
                        c
                    } else {
                        '_'
                    }
                })
                .collect()
        }

        use std::io::Write;
        let dir = format!("/tmp/zjit-iongraph-{}", std::process::id());
        std::fs::create_dir_all(&dir).expect("Unable to create directory.");
        let sanitized = sanitize_for_filename(function_name);
        let path = format!("{dir}/func_{sanitized}.json");
        let mut file = std::fs::File::create(path).unwrap();
        let json = Json::object()
            .insert("name", function_name)
            .insert("passes", passes)
            .build();
        writeln!(file, "{json}").unwrap();
    }

    /// Validates the following:
    /// 1. Basic block jump args match parameter arity.
    /// 2. Every terminator must be in the last position.
    /// 3. Every block must have a terminator.
    fn validate_block_terminators_and_jumps(&self) -> Result<(), ValidationError> {
        let check_edge = |block_id: BlockId, edge: &BranchEdge| -> Result<(), ValidationError> {
            let target_len = self.blocks[edge.target].params.len();
            let args_len = edge.args.len();
            if target_len != args_len {
                return Err(ValidationError::MismatchedBlockArity(block_id, target_len, args_len));
            }
            Ok(())
        };

        for block_id in self.reverse_post_order() {
            let insns = &self.blocks[block_id].insns;
            for (idx, insn_id) in insns.iter().enumerate() {
                // No need for resolve(): we only look at edge targets/arity and terminators.
                let insn = self.find_ref(*insn_id);
                // Validate arity for all branch edges
                match insn {
                    Insn::Jump(edge) => {
                        check_edge(block_id, edge)?;
                    }
                    Insn::CondBranch { if_true, if_false, .. } => {
                        check_edge(block_id, if_true)?;
                        check_edge(block_id, if_false)?;
                    }
                    Insn::CondBranchHasType(insn) => {
                        check_edge(block_id, &insn.if_true)?;
                        check_edge(block_id, &insn.if_false)?;
                    }
                    Insn::CondBranchTest { if_true, if_false, .. } => {
                        check_edge(block_id, if_true)?;
                        check_edge(block_id, if_false)?;
                    }
                    _ => {}
                }

                if insn.is_terminator() {
                    // Blow up if we have a terminator that isn't at the end
                    // of the block.
                    if idx != insns.len() - 1 {
                        return Err(ValidationError::TerminatorNotAtEnd(block_id, *insn_id, idx))
                    }
                }
                // If the last instruction isn't a terminator, return an error
                if idx == insns.len() - 1 {
                    if !insn.is_terminator() {
                        return Err(ValidationError::BlockHasNoTerminator(block_id));
                    }
                }
            }
        }
        Ok(())
    }

    /// Check that we have a reducible control-flow graph. Some optimizations and assumptions
    /// assume reducibility (TODO: which?).
    ///
    /// A CFG is irreducible if it contains a back-edge `B->H` to a loop header `H` where `B` is
    /// not dominated by `H`.
    fn validate_reducible(&self) -> Result<(), ValidationError> {
        let rpo = self.reverse_post_order();
        let mut rpo_index = vec![0; self.blocks.len()];
        for (idx, &block) in rpo.iter().enumerate() {
            rpo_index[block] = idx;
        }
        let dominators = Dominators::new(self);
        for block in rpo {
            for target in self.successors(block) {
                if rpo_index[target] <= rpo_index[block] {
                    // This is a back-edge. Check that the target dominates the source.
                    if !dominators.is_dominated_by(block, target) {
                        return Err(ValidationError::IrreducibleLoopEdge(block, target));
                    }
                }
            }
        }
        Ok(())
    }

    // This performs a dataflow def-analysis over the entire CFG to detect any
    // possibly undefined instruction operands.
    fn validate_definite_assignment(&self) -> Result<(), ValidationError> {
        // Map of block ID -> InsnSet
        // Initialize with all missing values at first, to catch if a jump target points to a
        // missing location.
        let mut assigned_in = vec![None; self.num_blocks()];
        let rpo = self.reverse_post_order();
        // Begin with every block having every variable defined, except for entries_block, which
        // starts with nothing defined.
        for &block in &rpo {
            if block == self.entries_block {
                assigned_in[block] = Some(InsnSet::with_capacity(self.insns.len()));
            } else {
                let mut all_ones = InsnSet::with_capacity(self.insns.len());
                all_ones.insert_all();
                assigned_in[block] = Some(all_ones);
            }
        }
        let mut worklist = VecDeque::with_capacity(self.num_blocks());
        worklist.push_back(self.entries_block);
        while let Some(block) = worklist.pop_front() {
            let mut assigned = assigned_in[block].clone().unwrap();
            for &param in &self.blocks[block].params {
                assigned.insert(param);
            }
            for &insn_id in &self.blocks[block].insns {
                let insn_id = self.union_find.borrow().find_const(insn_id);
                // No need for resolve(): we only look at jump targets here, and the
                // operand check below resolves each operand itself.
                let insn = self.find_ref(insn_id);
                let mut propagate = |target: BlockId| -> Result<(), ValidationError> {
                    let Some(block_in) = assigned_in[target].as_mut() else {
                        return Err(ValidationError::JumpTargetNotInRPO(target));
                    };
                    if block_in.intersect_with(&assigned) {
                        worklist.push_back(target);
                    }
                    Ok(())
                };
                match insn {
                    Insn::Jump(edge) => propagate(edge.target)?,
                    Insn::CondBranch { if_true, if_false, .. } => {
                        propagate(if_true.target)?;
                        propagate(if_false.target)?;
                    }
                    Insn::CondBranchHasType(insn) => {
                        propagate(insn.if_true.target)?;
                        propagate(insn.if_false.target)?;
                    }
                    Insn::CondBranchTest { if_true, if_false, .. } => {
                        propagate(if_true.target)?;
                        propagate(if_false.target)?;
                    }
                    Insn::Entries { targets } => {
                        for &target in targets {
                            propagate(target)?;
                        }
                    }
                    insn if insn.has_output() => {
                        assigned.insert(insn_id);
                    }
                    _ => {}
                }
            }
        }
        // Check that each instruction's operands are assigned
        for &block in &rpo {
            let mut assigned = assigned_in[block].clone().unwrap();
            for &param in &self.blocks[block].params {
                assigned.insert(param);
            }
            for &insn_id in &self.blocks[block].insns {
                let insn_id = self.union_find.borrow().find_const(insn_id);
                self.insns[insn_id].try_for_each_operand(|operand| {
                    let operand = self.union_find.borrow().find_const(operand);
                    if !assigned.get(operand) {
                        return Err(ValidationError::OperandNotDefined(block, insn_id, operand));
                    }
                    Ok(())
                })?;
                if self.insns[insn_id].has_output() {
                    assigned.insert(insn_id);
                }
            }
        }
        Ok(())
    }

    /// Checks that each instruction('s representative) appears only once in the CFG.
    fn validate_insn_uniqueness(&self) -> Result<(), ValidationError> {
        let mut seen = InsnSet::with_capacity(self.insns.len());
        for block_id in self.reverse_post_order() {
            for &insn_id in &self.blocks[block_id].insns {
                let insn_id = self.union_find.borrow().find_const(insn_id);
                if !seen.insert(insn_id) {
                    return Err(ValidationError::DuplicateInstruction(block_id, insn_id));
                }
            }
        }
        Ok(())
    }

    fn assert_subtype(&self, user: InsnId, operand: InsnId, expected: Type) -> Result<(), ValidationError> {
        let actual = self.type_of(operand);
        if !actual.is_subtype(expected) {
            return Err(ValidationError::MismatchedOperandType(user, operand, format!("{expected}"), format!("{actual}")));
        }
        Ok(())
    }

    fn validate_insn_type(&self, insn_id: InsnId) -> Result<(), ValidationError> {
        let insn_id = self.union_find.borrow().find_const(insn_id);
        // No need for resolve(): type_of() resolves operands for us.
        match *self.find_ref(insn_id) {
            // Instructions with no InsnId operands (except state) or nothing to assert
            Insn::Const { .. }
            | Insn::Comment { .. }
            | Insn::Param
            | Insn::LoadArg { .. }
            | Insn::PutSpecialObject { .. }
            | Insn::LoadField { .. }
            | Insn::GetConstantPath { .. }
            | Insn::IsBlockGiven { .. }
            | Insn::GetGlobal { .. }
            | Insn::LoadPC
            | Insn::LoadSP
            | Insn::LoadEC
            | Insn::GetEP { .. }
            | Insn::BreakPoint | Insn::Unreachable
            | Insn::LoadSelf
            | Insn::Snapshot { .. }
            | Insn::Jump { .. }
            | Insn::Entries { .. }
            | Insn::EntryPoint { .. }
            | Insn::PatchPoint { .. }
            | Insn::SideExit { .. }
            | Insn::IncrCounter { .. }
            | Insn::IncrCounterPtr { .. }
            | Insn::CheckInterrupts { .. }
            | Insn::GetClassVar { .. }
            | Insn::GetSpecialNumber { .. }
            | Insn::GetSpecialSymbol { .. }
            | Insn::GetBlockParam { .. }
            | Insn::SymToProc { .. }
            | Insn::StoreField { .. } => {
                Ok(())
            }
            // Instructions with 1 Ruby object operand
            Insn::Test { val }
            | Insn::BoolNegate { val }
            | Insn::IsMethodCfunc { val, .. }
            | Insn::SetGlobal { val, .. }
            | Insn::SetLocal { val, .. }
            | Insn::SetClassVar { val, .. }
            | Insn::Return { val }
            | Insn::Throw { val, .. }
            | Insn::GuardType { val, .. }
            | Insn::ToArray { val, .. }
            | Insn::ToNewArray { val, .. }
            | Insn::Defined { v: val, .. }
            | Insn::ObjectAlloc { val, .. }
            | Insn::DupArrayInclude { target: val, .. }
            | Insn::GetIvar { self_val: val, .. }
            | Insn::CCall { recv: val, .. }
            | Insn::FixnumBitCheck { val, .. } // TODO (https://github.com/Shopify/ruby/issues/859) this should check Fixnum, but then test_checkkeyword_tests_fixnum_bit fails
            | Insn::DefinedIvar { self_val: val, .. } => {
                self.assert_subtype(insn_id, val, types::BasicObject)
            }
            // Instructions with 2 Ruby object operands
            Insn::SetIvar { self_val: left, val: right, .. }
            | Insn::NewRange { low: left, high: right, .. }
            | Insn::CheckMatch { target: left, pattern: right, .. }
            | Insn::WriteBarrier { recv: left, val: right } => {
                self.assert_subtype(insn_id, left, types::RubyValue)?;
                self.assert_subtype(insn_id, right, types::RubyValue)
            }
            Insn::GetConstant { klass, allow_nil, .. } => {
                self.assert_subtype(insn_id, klass, types::BasicObject)?;
                self.assert_subtype(insn_id, allow_nil, types::BoolExact)
            }
            Insn::AnyToString { val, .. } => {
                self.assert_subtype(insn_id, val, types::BasicObject)
            }
            Insn::FixnumToString { val, .. } => {
                self.assert_subtype(insn_id, val, types::Fixnum)
            }
            Insn::PushInlineFrame { recv, block, .. } => {
                self.assert_subtype(insn_id, recv, types::BasicObject)?;
                match block {
                    Some(BlockHandler::BlockArgProc(proc_id)) => self.assert_subtype(insn_id, proc_id, Type::from_class(unsafe { rb_cProc }))?,
                    Some(BlockHandler::SpecVal(bh)) => self.assert_subtype(insn_id, bh, types::CInt64)?,
                    _ => {}
                }
                Ok(())
            }
            // Instructions with recv and a Vec of Ruby objects
            | Insn::Send { recv, ref args, .. }
            | Insn::SendForward { recv, ref args, .. }
            | Insn::InvokeSuper { recv, ref args, .. }
            | Insn::InvokeSuperForward { recv, ref args, .. }
            | Insn::InvokeBuiltin { recv, ref args, .. }
            | Insn::InvokeProc { recv, ref args, .. }
            | Insn::ArrayInclude { target: recv, elements: ref args, .. } => {
                self.assert_subtype(insn_id, recv, types::BasicObject)?;
                for &arg in args {
                    self.assert_subtype(insn_id, arg, types::BasicObject)?;
                }
                Ok(())
            }
            Insn::SendDirect(ref insn) => {
                self.assert_subtype(insn_id, insn.recv, types::BasicObject)?;
                for &arg in &insn.args {
                    self.assert_subtype(insn_id, arg, types::BasicObject)?;
                }
                match insn.block {
                    Some(BlockHandler::BlockArgProc(proc_id)) => self.assert_subtype(insn_id, proc_id, Type::from_class(unsafe { rb_cProc }))?,
                    Some(BlockHandler::SpecVal(bh)) => self.assert_subtype(insn_id, bh, types::CInt64)?,
                    _ => {}
                }
                Ok(())
            }
            Insn::CCallWithFrame(ref insn) => {
                self.assert_subtype(insn_id, insn.recv, types::BasicObject)?;
                for &arg in &insn.args {
                    self.assert_subtype(insn_id, arg, types::BasicObject)?;
                }
                Ok(())
            }
            Insn::CCallVariadic(ref insn) => {
                self.assert_subtype(insn_id, insn.recv, types::BasicObject)?;
                for &arg in &insn.args {
                    self.assert_subtype(insn_id, arg, types::BasicObject)?;
                }
                Ok(())
            }
            Insn::ArrayPackBuffer { ref elements, fmt, buffer, .. } => {
                self.assert_subtype(insn_id, fmt, types::BasicObject)?;
                if let Some(buffer) = buffer {
                    self.assert_subtype(insn_id, buffer, types::BasicObject)?;
                }
                for &element in elements {
                    self.assert_subtype(insn_id, element, types::BasicObject)?;
                }
                Ok(())
            }
            // Instructions with a Vec of Ruby objects
            Insn::InvokeBlock { ref args, .. }
            | Insn::InvokeBlockIseqDirect { ref args, .. }
            | Insn::InvokeBlockIfunc { ref args, .. }
            | Insn::NewArray { elements: ref args, .. }
            | Insn::ArrayHash { elements: ref args, .. }
            | Insn::ArrayMin { elements: ref args, .. }
            | Insn::ArrayMax { elements: ref args, .. } => {
                for &arg in args {
                    self.assert_subtype(insn_id, arg, types::BasicObject)?;
                }
                Ok(())
            }
            Insn::NewHash { ref elements, .. } => {
                if elements.len() % 2 != 0 {
                    return Err(ValidationError::MiscValidationError(insn_id, "NewHash elements length is not even".to_string()));
                }
                for &element in elements {
                    self.assert_subtype(insn_id, element, types::BasicObject)?;
                }
                Ok(())
            }
            Insn::StringConcat { ref strings, .. }
            | Insn::ToRegexp { values: ref strings, .. } => {
                for &string in strings {
                    self.assert_subtype(insn_id, string, types::String)?;
                }
                Ok(())
            }
            // Instructions with String operands
            Insn::StringCopy { val, .. } => self.assert_subtype(insn_id, val, types::StringExact),
            Insn::StringIntern { val, .. } => self.assert_subtype(insn_id, val, types::String),
            Insn::StringAppend { recv, other, .. } => {
                self.assert_subtype(insn_id, recv, types::StringExact)?;
                self.assert_subtype(insn_id, other, types::String)
            }
            Insn::StringAppendCodepoint { recv, other, .. } => {
                self.assert_subtype(insn_id, recv, types::StringExact)?;
                self.assert_subtype(insn_id, other, types::Fixnum)
            }
            Insn::StringEqual { left, right } => {
                self.assert_subtype(insn_id, left, types::String)?;
                self.assert_subtype(insn_id, right, types::String)
            }
            // Instructions with Array operands
            Insn::ArrayDup { val, .. } => self.assert_subtype(insn_id, val, types::ArrayExact),
            Insn::ArrayExtend { left, right, .. } => {
                // TODO(max): Do left and right need to be ArrayExact?
                self.assert_subtype(insn_id, left, types::Array)?;
                self.assert_subtype(insn_id, right, types::Array)
            }
            Insn::ArrayPush { array, .. }
            | Insn::ArrayPop { array, .. }
            | Insn::ArrayLength { array, .. } => {
                self.assert_subtype(insn_id, array, types::Array)
            }
            Insn::ArrayAref { array, index } => {
                self.assert_subtype(insn_id, array, types::Array)?;
                self.assert_subtype(insn_id, index, types::CInt64)
            }
            Insn::ArrayArefChecked { array, index, length } => {
                self.assert_subtype(insn_id, array, types::Array)?;
                self.assert_subtype(insn_id, index, types::CInt64)?;
                self.assert_subtype(insn_id, length, types::CInt64)
            }
            Insn::ArrayStore { array, index, val, .. } => {
                self.assert_subtype(insn_id, array, types::Array)?;
                self.assert_subtype(insn_id, index, types::CInt64)?;
                self.assert_subtype(insn_id, val, types::BasicObject)
            }
            Insn::AdjustBounds { index, length } => {
                self.assert_subtype(insn_id, index, types::CInt64)?;
                self.assert_subtype(insn_id, length, types::CInt64)
            }
            // Instructions with Hash operands
            Insn::HashAref { hash, .. }
            | Insn::HashAset { hash, .. } => self.assert_subtype(insn_id, hash, types::HashExact),
            Insn::HashDup { val, .. } => self.assert_subtype(insn_id, val, types::HashExact),
            // Other
            Insn::ObjectAllocClass { class, .. } => {
                if !class_has_leaf_allocator(class) {
                    return Err(ValidationError::MiscValidationError(insn_id, "ObjectAllocClass must have leaf allocator".to_string()));
                }
                Ok(())
            }
            Insn::IsBitEqual { left, right }
            | Insn::IsBitNotEqual { left, right } => {
                if self.is_a(left, types::CInt) && self.is_a(right, types::CInt) {
                    // TODO(max): Check that int sizes match
                    Ok(())
                } else if self.is_a(left, types::CPtr) && self.is_a(right, types::CPtr) {
                    Ok(())
                } else if self.is_a(left, types::RubyValue) && self.is_a(right, types::RubyValue) {
                    Ok(())
                } else {
                    Err(ValidationError::MiscValidationError(insn_id, "IsBitEqual can only compare CInt/CInt or RubyValue/RubyValue".to_string()))
                }
            }
            Insn::IntAdd { left, right }
            | Insn::IntLt { left, right } => {
                self.assert_subtype(insn_id, left, types::CInt64)?;
                self.assert_subtype(insn_id, right, types::CInt64)
            }
            Insn::IntAnd { left, right }
            | Insn::IntOr { left, right } => {
                // TODO: Expand this to other matching C integer sizes when we need them.
                let left_type = self.type_of(left);
                if left_type.is_subtype(types::CInt64) {
                    self.assert_subtype(insn_id, right, types::CInt64)
                } else if left_type.is_subtype(types::CUInt64) {
                    self.assert_subtype(insn_id, right, types::CUInt64)
                } else {
                    let all_ints = types::CInt64.union(types::CUInt64);
                    self.assert_subtype(insn_id, left, all_ints)?;
                    self.assert_subtype(insn_id, right, all_ints)
                }
            }
            Insn::BoxBool { val }
            | Insn::CondBranch { val, .. } => {
                self.assert_subtype(insn_id, val, types::CBool)
            }
            Insn::BoxFixnum { val, .. } => self.assert_subtype(insn_id, val, types::CInt64),
            Insn::UnboxFixnum { val } => {
                self.assert_subtype(insn_id, val, types::Fixnum)
            }
            Insn::FixnumAref { recv, index } => {
                self.assert_subtype(insn_id, recv, types::Fixnum)?;
                self.assert_subtype(insn_id, index, types::Fixnum)
            }
            Insn::FixnumAdd { left, right, .. }
            | Insn::FixnumSub { left, right, .. }
            | Insn::FixnumMult { left, right, .. }
            | Insn::FixnumDiv { left, right, .. }
            | Insn::FixnumMod { left, right, .. }
            | Insn::FixnumEq { left, right }
            | Insn::FixnumLt { left, right }
            | Insn::FixnumLe { left, right }
            | Insn::FixnumGt { left, right }
            | Insn::FixnumGe { left, right }
            | Insn::FixnumAnd { left, right }
            | Insn::FixnumOr { left, right }
            | Insn::FixnumXor { left, right }
            => {
                self.assert_subtype(insn_id, left, types::Fixnum)?;
                self.assert_subtype(insn_id, right, types::Fixnum)
            }
            Insn::NewRangeFixnum { low, high, .. } => {
                let fixnum_or_nil = types::Fixnum.union(types::NilClass);
                self.assert_subtype(insn_id, low, fixnum_or_nil)?;
                self.assert_subtype(insn_id, high, fixnum_or_nil)
            }
            Insn::UnboxFloat { val } => {
                self.assert_subtype(insn_id, val, types::Flonum)
            }
            Insn::UnboxRubyFloat { val } => {
                self.assert_subtype(insn_id, val, types::Float)
            }
            Insn::FixnumToF64 { val } => {
                self.assert_subtype(insn_id, val, types::Fixnum)
            }
            Insn::BoxFloat { val, .. } => {
                self.assert_subtype(insn_id, val, types::CDouble)
            }
            Insn::F64GuardNonnegative { val, .. } => {
                self.assert_subtype(insn_id, val, types::CDouble)
            }
            Insn::F64BinOp { left, right, .. }
            | Insn::F64Pow { left, right }
            | Insn::F64BoolCmp { left, right, .. } => {
                self.assert_subtype(insn_id, left, types::CDouble)?;
                self.assert_subtype(insn_id, right, types::CDouble)
            }
            Insn::F64UnaryOp { val, .. }
            | Insn::F64Sin { val }
            | Insn::F64Cos { val } => {
                self.assert_subtype(insn_id, val, types::CDouble)
            }
            Insn::F64FixnumBoolCmp { left, right, .. } => {
                self.assert_subtype(insn_id, left, types::CDouble)?;
                self.assert_subtype(insn_id, right, types::Fixnum)
            }
            Insn::F64ToFixnum { val, .. } => {
                self.assert_subtype(insn_id, val, types::CDouble)
            }
            Insn::FixnumLShift { left, shift_amount, .. }
            | Insn::FixnumRShift { left, shift_amount } => {
                self.assert_subtype(insn_id, left, types::Fixnum)?;
                if shift_amount > 63 {
                    return Err(ValidationError::MiscValidationError(insn_id, format!("shift amount {shift_amount} must be less than 64")));
                }
                Ok(())
            }
            Insn::GuardBitEquals { val, expected, .. } => {
                match expected {
                    Const::Value(_) => self.assert_subtype(insn_id, val, types::RubyValue),
                    Const::CInt8(_) => self.assert_subtype(insn_id, val, types::CInt8),
                    Const::CInt16(_) => self.assert_subtype(insn_id, val, types::CInt16),
                    Const::CInt32(_) => self.assert_subtype(insn_id, val, types::CInt32),
                    Const::CInt64(_) => self.assert_subtype(insn_id, val, types::CInt64),
                    Const::CUInt8(_) => self.assert_subtype(insn_id, val, types::CUInt8),
                    Const::CUInt16(_) => self.assert_subtype(insn_id, val, types::CUInt16),
                    Const::CUInt32(_) => self.assert_subtype(insn_id, val, types::CUInt32),
                    Const::CAttrIndex(_) => self.assert_subtype(insn_id, val, types::CAttrIndex),
                    Const::CShape(_) => self.assert_subtype(insn_id, val, types::CShape),
                    Const::CUInt64(_) => self.assert_subtype(insn_id, val, types::CUInt64),
                    Const::CBool(_) => self.assert_subtype(insn_id, val, types::CBool),
                    Const::CDouble(_) => self.assert_subtype(insn_id, val, types::CDouble),
                    Const::CPtr(_) => self.assert_subtype(insn_id, val, types::CPtr),
                }
            }
            Insn::GuardAnyBitSet { val, mask, .. }
            | Insn::GuardNoBitsSet { val, mask, .. } => {
                match mask {
                    Const::CUInt8(_) | Const::CUInt16(_) | Const::CUInt32(_) | Const::CUInt64(_)
                        if self.is_a(val, types::CInt) || self.is_a(val, types::RubyValue) => {
                        Ok(())
                    }
                    _ => {
                        Err(ValidationError::MiscValidationError(insn_id, "GuardAnyBitSet/GuardNoBitsSet can only compare RubyValue/CUInt or CInt/CUInt".to_string()))
                    }
                }
            }
            Insn::GuardNotNull { val, .. } => self.assert_subtype(insn_id, val, types::CPtr),
            Insn::GuardLess { left, right, .. }
            | Insn::GuardGreaterEq { left, right, .. } => {
                self.assert_subtype(insn_id, left, types::CInt64)?;
                self.assert_subtype(insn_id, right, types::CInt64)
            },
            Insn::StringCoderange { string, cached } => {
                self.assert_subtype(insn_id, string, types::String)?;
                self.assert_subtype(insn_id, cached, types::CInt64)
            },
            Insn::StringGetbyte { string, index } => {
                self.assert_subtype(insn_id, string, types::String)?;
                self.assert_subtype(insn_id, index, types::CInt64)
            },
            Insn::StringByteslice { string, beg, len, .. } => {
                self.assert_subtype(insn_id, string, types::String)?;
                self.assert_subtype(insn_id, beg, types::Fixnum)?;
                self.assert_subtype(insn_id, len, types::Fixnum)
            },
            Insn::StringSetbyteFixnum { string, index, value } => {
                self.assert_subtype(insn_id, string, types::String)?;
                self.assert_subtype(insn_id, index, types::Fixnum)?;
                self.assert_subtype(insn_id, value, types::Fixnum)
            }
            Insn::LoadFixnum { ptr, .. } => {
                self.assert_subtype(insn_id, ptr, types::CPtr)
            },
            Insn::IsA { val, class } => {
                self.assert_subtype(insn_id, val, types::BasicObject)?;
                self.assert_subtype(insn_id, class, types::Class)
            }
            Insn::RefineType { .. } => Ok(()),
            Insn::CondBranchHasType(ref insn) => self.assert_subtype(insn_id, insn.val, types::BasicObject),
            Insn::CondBranchTest { val, .. } => self.assert_subtype(insn_id, val, types::BasicObject),
            Insn::IsBlockParamModified { flags } => self.assert_subtype(insn_id, flags, types::CUInt64),
            // Frame instructions have no output to validate; their operands
            // are validated by the recv+args group (PushLightweightFrame)
            // or the state-only group (PopLightweightFrame).
            Insn::PopInlineFrame { .. } => Ok(()),
        }
    }

    /// Check that insn types match the expected types for each instruction.
    fn validate_types(&self) -> Result<(), ValidationError> {
        for block_id in self.reverse_post_order() {
            for &insn_id in &self.blocks[block_id].insns {
                self.validate_insn_type(insn_id)?;
            }
        }
        Ok(())
    }

    /// Run all validation passes we have.
    pub fn validate(&self) -> Result<(), ValidationError> {
        self.validate_block_terminators_and_jumps()?;
        self.validate_reducible()?;
        self.validate_definite_assignment()?;
        self.validate_insn_uniqueness()?;
        self.validate_types()?;
        Ok(())
    }

    /// Dispatch an ivar access to profiled shapes. Callbacks generate the optimized access and
    /// generic fallback, optionally returning a value to pass through the join block.
    fn dispatch_ivar<T: Copy>(
        &mut self,
        profiles: &[T],
        mut block: BlockId,
        insn_idx: u32,
        self_param: InsnId,
        exit_id: InsnId,
        no_profile_reason: SideExitReason,
        fallback_counter: Counter,
        has_result: bool,
        profile_shape: impl Fn(T) -> ShapeId,
        mut emit_optimized: impl FnMut(&mut Function, BlockId, T) -> Option<InsnId>,
        mut emit_fallback: impl FnMut(&mut Function, BlockId) -> Option<InsnId>,
    ) -> Option<(BlockId, Option<InsnId>)> {
        // 0 profiles: Generate a recompile exit or a fallback. No need for new HIR blocks.
        if profiles.is_empty() {
            if self.policy.no_side_exits {
                self.count(block, fallback_counter);
                let result = emit_fallback(self, block);
                assert_eq!(has_result, result.is_some());
                return Some((block, result));
            } else {
                self.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(no_profile_reason), recompile: Some(Recompile) });
                return None;
            }
        }
        // 1 profile: Generate a monomorphic ivar access with a guard if allowed by policy. No need for new HIR blocks.
        if profiles.len() == 1 && !self.policy.no_side_exits {
            let actual = self.load_shape(block, self_param);
            self.guard_shape(block, actual, profile_shape(profiles[0]), exit_id, Some(Recompile));
            let result = emit_optimized(self, block, profiles[0]);
            assert_eq!(has_result, result.is_some());
            return Some((block, result));
        }

        // Otherwise, make HIR blocks to handle different shapes or a fallback, and let them jump to join_block.
        let edge = |target: BlockId| BranchEdge { target, args: vec![] };
        let branch = |cond: InsnId, if_true: BlockId, if_false: BlockId| Insn::CondBranch { val: cond, if_true: edge(if_true), if_false: edge(if_false) };
        let result_edge = |target: BlockId, result: Option<InsnId>| {
            assert_eq!(has_result, result.is_some());
            BranchEdge { target, args: result.into_iter().collect() }
        };
        let actual = self.load_shape(block, self_param);
        let last_shape_index = profiles.len() - 1;
        let join_block = self.new_block(insn_idx);
        let result = has_result.then(|| self.push_insn(join_block, Insn::Param));
        for (i, &profile) in profiles.iter().enumerate() {
            let optimized_block = self.new_block(insn_idx);
            if i == last_shape_index {
                if self.policy.no_side_exits {
                    // If the policy doesn't allow exits, make a fallback block and jump to it if the shape doesn't match.
                    let expected = self.push_insn(block, Insn::Const { val: Const::CShape(profile_shape(profile)) });
                    let matches = self.push_insn(block, Insn::IsBitEqual { left: actual, right: expected });
                    let fallback_block = self.new_block(insn_idx);
                    self.push_insn(block, branch(matches, optimized_block, fallback_block));
                    self.count(fallback_block, fallback_counter);
                    let fallback_result = emit_fallback(self, fallback_block);
                    self.push_insn(fallback_block, Insn::Jump(result_edge(join_block, fallback_result)));
                } else {
                    // If the policy allows exits, exit to the interpreter if the shape doesn't match.
                    self.guard_shape(block, actual, profile_shape(profile), exit_id, Some(Recompile));
                    // TODO(max): Don't make a new block in this case
                    self.push_insn(block, Insn::Jump(edge(optimized_block)));
                }
            } else {
                // If this is not the last profiled shape, let the guard jump to the next block.
                let expected = self.push_insn(block, Insn::Const { val: Const::CShape(profile_shape(profile)) });
                let matches = self.push_insn(block, Insn::IsBitEqual { left: actual, right: expected });
                let next_block = self.new_block(insn_idx);
                self.push_insn(block, branch(matches, optimized_block, next_block));
                block = next_block;
            }
            let optimized_result = emit_optimized(self, optimized_block, profile);
            self.push_insn(optimized_block, Insn::Jump(result_edge(join_block, optimized_result)));
        }
        Some((join_block, result))
    }

    /// Return Some(InsnId) if we generated any code to load an ivar and None if we only generated
    /// an unconditional SideExit (in which case we should end the block).
    fn dispatch_getivar(
        &mut self,
        profiled_types: &[ProfiledType],
        block: BlockId,
        insn_idx: u32,
        self_param: InsnId,
        id: ID,
        ic: *const iseq_inline_iv_cache_entry,
        exit_id: InsnId,
    ) -> Option<(BlockId, InsnId)> {
        let (block, result) = self.dispatch_ivar(
            profiled_types,
            block,
            insn_idx,
            self_param,
            exit_id,
            SideExitReason::NoProfileGetIvar,
            Counter::getivar_fallback_no_side_exits,
            true,
            |profiled_type| profiled_type.shape(),
            |fun, block, profiled_type| Some(
                if fun.assume_ivar_read_ractor_independent(block, profiled_type.shape(), exit_id) {
                    fun.load_ivar(block, self_param, profiled_type, id)
                } else {
                    fun.count(block, Counter::getivar_fallback_multi_ractor);
                    fun.push_insn(block, Insn::GetIvar { self_val: self_param, id, ic, state: exit_id })
                }
            ),
            |fun, block| Some(fun.push_insn(block, Insn::GetIvar { self_val: self_param, id, ic, state: exit_id })),
        )?;
        Some((block, result.unwrap()))
    }

    /// Return Some(BlockId) if we generated a setivar or None if we only generated an
    /// unconditional SideExit (in which case we should end the block).
    fn dispatch_setivar(
        &mut self,
        specs: &[SetIvarSpec],
        unoptimized_reason: Option<Counter>,
        block: BlockId,
        insn_idx: u32,
        self_param: InsnId,
        id: ID,
        ic: *const iseq_inline_iv_cache_entry,
        val: InsnId,
        exit_id: InsnId,
    ) -> Option<BlockId> {
        if specs.is_empty() {
            if let Some(counter) = unoptimized_reason {
                self.count(block, counter);
                self.push_insn(block, Insn::SetIvar { self_val: self_param, id, ic, val, state: exit_id });
                return Some(block);
            }
        }
        let (block, result) = self.dispatch_ivar(
            specs,
            block,
            insn_idx,
            self_param,
            exit_id,
            SideExitReason::NoProfileSetIvar,
            Counter::setivar_fallback_no_side_exits,
            false,
            |spec| spec.profiled_type.shape(),
            |fun, block, spec| {
                fun.emit_optimized_setivar(block, self_param, id, val, spec);
                None
            },
            |fun, block| {
                fun.push_insn(block, Insn::SetIvar { self_val: self_param, id, ic, val, state: exit_id });
                None
            },
        )?;
        assert!(result.is_none());
        Some(block)
    }
}

impl<'a> std::fmt::Display for FunctionPrinter<'a> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        let fun = &self.fun;
        // In tests, there may not be an iseq to get location from.
        let iseq_name = if fun.iseq.is_null() {
            String::from("<manual>")
        } else {
            iseq_get_location(fun.iseq, 0)
        };

        // In tests, strip the line number for builtin ISEQs to make tests stable across line changes
        let iseq_name = if cfg!(test) && iseq_name.contains("@<internal:") {
            iseq_name[..iseq_name.rfind(':').unwrap()].to_string()
        } else {
            iseq_name
        };
        writeln!(f, "fn {iseq_name}:")?;
        for block_id in fun.reverse_post_order() {
            if !self.display_snapshot_and_tp_patchpoints && block_id == fun.entries_block {
                // Unless we're doing --zjit-dump-hir=all, skip the entries superblock -- it's an
                // internal CFG artifact
                continue;
            }
            write!(f, "{block_id}(")?;
            if !fun.blocks[block_id].params.is_empty() {
                let mut sep = "";
                for param in &fun.blocks[block_id].params {
                    write!(f, "{sep}{param}")?;
                    let insn_type = fun.type_of(*param);
                    if !insn_type.is_subtype(types::Empty) {
                        write!(f, ":{}", insn_type.print(&self.ptr_map))?;
                    }
                    sep = ", ";
                }
            }
            writeln!(f, "):")?;
            for insn_id in &fun.blocks[block_id].insns {
                let insn = fun.find(*insn_id);
                if !self.display_snapshot_and_tp_patchpoints &&
                    matches!(insn, Insn::Snapshot {..} | Insn::PatchPoint { invariant: Invariant::NoTracePoint, .. }) {
                    continue;
                }
                write!(f, "  ")?;
                if insn.has_output() {
                    let insn_type = fun.type_of(*insn_id);
                    if insn_type.is_subtype(types::Empty) {
                        write!(f, "{insn_id} = ")?;
                    } else {
                        write!(f, "{insn_id}:{} = ", insn_type.print(&self.ptr_map))?;
                    }
                }
                writeln!(f, "{}", insn.print(&self.ptr_map, Some(self)))?;
            }
        }
        Ok(())
    }
}

/// Whether we have to assume `iseq`'s EP is shared with other frames, either because it starts
/// out escaped or because it has escaped at some point. Locals of such a frame live in EP memory
/// rather than only in HIR values.
fn iseq_ep_escaped(iseq: IseqPtr) -> bool {
    iseq_ep_starts_escaped(iseq) || iseq_seen_ep_escape(iseq)
}

/// Put the locals that `blockiseq` can access into frame memory before a with-block call, and
/// return the `Snapshot` that call should use as its deopt state. `exit_id` is returned unchanged
/// when there is nothing to spill, including when `blockiseq` is null (no literal block).
fn spill_locals_for_block(
    fun: &mut Function,
    profiles: &mut ProfileOracle,
    block: BlockId,
    blockiseq: IseqPtr,
    exit_state: &FrameState,
    exit_id: InsnId,
    ep_escaped: bool,
) -> InsnId {
    // Local variables of `iseq` that the block `blockiseq` (or any iseq nested within
    // the block) syntactically read or write.
    fn block_accessed_local_set(iseq: IseqPtr, blockiseq: IseqPtr, num_locals: usize, ep_escaped: bool) -> LocalSet {
        let mut accessed = LocalSet::with_capacity(num_locals);
        if ep_escaped {
            accessed.insert_all();
            return accessed;
        }
        let outer_variables = unsafe { blockiseq.outer_variables() };
        for local_idx in 0..num_locals {
            let id = unsafe { rb_zjit_local_id(iseq, local_idx.try_into().unwrap()) };
            if outer_variables.local_access(id).is_some() {
                accessed.insert(local_idx);
            }
        }
        accessed
    }

    if blockiseq.is_null() {
        return exit_id;
    }
    let spilled = block_accessed_local_set(exit_state.iseq, blockiseq, exit_state.locals.len(), ep_escaped);
    if let Some(snapshot) = fun.spill_locals(block, exit_state, spilled, ep_escaped) {
        // Profiles are keyed by `Snapshot`, and only `exit_id` gets entries from `profile_stack()`.
        // Copy them over so the call can still specialize on its profiled receiver and arguments.
        profiles.copy_entries(exit_id, snapshot);
        snapshot
    } else {
        exit_id
    }
}

#[derive(Debug, Clone)]
pub struct FrameState {
    pub iseq: IseqPtr,
    insn_idx: YarvInsnIdx,
    // Ruby bytecode instruction pointer
    pub pc: *const VALUE,

    stack: Vec<InsnId>,

    /// Values for local variables in `rb_iseq_constant_body::local_table` order.
    locals: Vec<InsnId>,
    /// The subset of locals that are already in frame memory prior to a safepoint, established by
    /// [`Function::spill_locals`]. Predominantly used for with-block sends for locals
    /// syntactically accessed within the block.
    spilled_locals: LocalSet,

    /// `InsnId` of the caller's post-send `Snapshot` for inlined frames; `None`
    /// for non-inlined frames. Stored as an instruction reference rather than
    /// an owned `FrameState` so that value remapping in the caller's `Snapshot`
    /// propagates here automatically, and so the caller's state has a single
    /// source of truth in the IR.
    caller: Option<InsnId>,

    /// Inlining nesting depth of this frame. The top-level (non-inlined) frame
    /// is depth 0; each level of inlining increments it by one. Codegen uses
    /// this to pick a distinct JITFrame slot per active inlined frame so that
    /// `cfp->jit_return` values do not alias across the shared native stack frame.
    /// This value's upper bound is three times the `inline_max_iterations` value. See [InlineDepth].
    pub depth: InlineDepth,
}

impl FrameState {
    /// Get the YARV instruction index for the current instruction
    pub fn insn_idx(&self) -> YarvInsnIdx {
        self.insn_idx
    }

    /// Whether an inlined frame called from this state has its receiver below its local table.
    /// A method call does, while an inlined block called by `invokeblock` doesn't.
    pub fn inlined_frame_has_receiver(&self) -> bool {
        let caller_opcode = unsafe { rb_iseq_bare_opcode_at_pc(self.iseq, self.pc) } as u32;
        caller_opcode != YARVINSN_invokeblock
    }

    /// Return itself without stack. Used by leaf calls with GC to reset SP to the base pointer.
    pub fn without_stack(&self) -> Self {
        let mut state = self.clone();
        state.stack.clear();
        state
    }

    /// Return itself with a truncated stack.
    pub fn with_stack_size(&self, stack_size: usize) -> Self {
        let mut state = self.clone();
        state.stack.truncate(stack_size);
        state
    }

    /// Return itself with send args replaced. Used when kwargs are reordered/synthesized for callee.
    /// `original_argc` is the number of args originally on the stack (before processing).
    fn with_replaced_args(&self, new_args: &[InsnId], original_argc: usize) -> Self {
        let mut state = self.clone();
        let args_start = state.stack.len() - original_argc;
        state.stack.truncate(args_start);
        state.stack.extend_from_slice(new_args);
        state
    }

    fn replace(&mut self, old: InsnId, new: InsnId) {
        for slot in &mut self.stack {
            if *slot == old {
                *slot = new;
            }
        }
        for slot in &mut self.locals {
            if *slot == old {
                *slot = new;
            }
        }
    }
}

/// Print adaptor for [`FrameState`]. See [`PtrPrintMap`].
pub struct FrameStatePrinter<'a> {
    inner: &'a FrameState,
    ptr_map: &'a PtrPrintMap,
}

impl FrameState {
    fn new(iseq: IseqPtr) -> FrameState {
        FrameState { iseq, pc: std::ptr::null::<VALUE>(), insn_idx: 0, stack: vec![], locals: vec![], caller: None, depth: 0, spilled_locals: LocalSet::with_capacity(0) }
    }

    /// Construct a `FrameState` for an inlined callee. `caller` is the `InsnId`
    /// of the caller's post-send `Snapshot`; `depth` is this frame's inlining depth.
    fn inlined(iseq: IseqPtr, caller: InsnId, depth: InlineDepth) -> FrameState {
        FrameState { caller: Some(caller), depth, ..FrameState::new(iseq) }
    }

    /// Get the number of stack operands
    pub fn stack_size(&self) -> usize {
        self.stack.len()
    }

    /// Iterate over all stack slots
    pub fn stack(&self) -> Iter<'_, InsnId> {
        self.stack.iter()
    }

    pub fn caller(&self) -> Option<InsnId> {
        self.caller
    }

    /// Iterate over all local variables
    pub fn locals(&self) -> Iter<'_, InsnId> {
        self.locals.iter()
    }

    pub fn spilled_locals(&self) -> &LocalSet {
        &self.spilled_locals
    }

    /// Push a stack operand
    fn stack_push(&mut self, opnd: InsnId) {
        self.stack.push(opnd);
    }

    /// Pop a stack operand
    fn stack_pop(&mut self) -> Result<InsnId, ParseError> {
        self.stack.pop().ok_or_else(|| ParseError::StackUnderflow(self.insn_idx))
    }

    fn stack_pop_n(&mut self, count: usize) -> Result<Vec<InsnId>, ParseError> {
        // Check if we have enough values on the stack
        let stack_len = self.stack.len();
        if stack_len < count {
            return Err(ParseError::StackUnderflow(self.insn_idx));
        }

        Ok(self.stack.split_off(stack_len - count))
    }

    /// Get a stack-top operand
    fn stack_top(&self) -> Result<InsnId, ParseError> {
        self.stack.last().ok_or_else(|| ParseError::StackUnderflow(self.insn_idx)).copied()
    }

    /// Set a stack operand at idx
    fn stack_setn(&mut self, idx: usize, opnd: InsnId) {
        let idx = self.stack.len() - idx - 1;
        self.stack[idx] = opnd;
    }

    /// Get a stack operand at idx
    fn stack_topn(&self, idx: usize) -> Result<InsnId, ParseError> {
        let Some(idx) = self.stack.len().checked_sub(idx + 1) else {
            return Err(ParseError::StackUnderflow(self.insn_idx));
        };
        self.stack.get(idx).ok_or_else(|| ParseError::StackUnderflow(self.insn_idx)).copied()
    }

    fn setlocal(&mut self, ep_offset: LocalEPOffset, opnd: InsnId) {
        let idx = ep_offset.to_local_idx(self.iseq);
        self.locals[idx] = opnd;
    }

    fn getlocal(&mut self, ep_offset: LocalEPOffset) -> InsnId {
        let idx = ep_offset.to_local_idx(self.iseq);
        self.locals[idx]
    }

    fn as_args(&self, self_param: InsnId) -> Vec<InsnId> {
        // We're currently passing around the self parameter as a basic block
        // argument because the register allocator uses a fixed register based
        // on the basic block argument index, which would cause a conflict if
        // we reuse an argument from another basic block.
        // TODO: Modify the register allocator to allow reusing an argument
        // of another basic block.
        let mut args = vec![self_param];
        args.extend(self.locals.iter().chain(self.stack.iter()).copied());
        args
    }

    /// Get the opcode for the current instruction
    pub fn get_opcode(&self) -> i32 {
        unsafe { rb_iseq_opcode_at_pc(self.iseq, self.pc) }
    }

    pub fn print<'a>(&'a self, ptr_map: &'a PtrPrintMap) -> FrameStatePrinter<'a> {
        FrameStatePrinter { inner: self, ptr_map }
    }
}

impl Display for FrameStatePrinter<'_> {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        let inner = self.inner;
        write!(f, "FrameState {{ pc: {:?}, stack: ", self.ptr_map.map_ptr(inner.pc))?;
        write_vec(f, &inner.stack)?;
        write!(f, ", locals: [")?;
        for (idx, local) in inner.locals.iter().enumerate() {
            let name: ID = unsafe { rb_zjit_local_id(inner.iseq, idx.try_into().unwrap()) };
            let name = name.contents_lossy();
            if idx > 0 { write!(f, ", ")?; }
            write!(f, "{name}={local}")?;
        }
        write!(f, "]")?;
        if let Some(caller) = inner.caller {
            write!(f, ", caller: {caller}")?;
        }
        write!(f, " }}")
    }
}

/// Return true if a `throw` in an inlined block, with `throw_state` and `epc` just past it, can
/// become a jump or a Return when the block has [InlinedBlockThrowTargets] for its tag.
/// Unwinding the block frame must not run an ensure clause.
fn block_throw_unwinds(iseq: IseqPtr, throw_state: u32, epc: u32) -> bool {
    throw_state & VM_THROW_NO_ESCAPE_FLAG == 0
        && !unsafe { rb_zjit_iseq_ensure_covers_p(iseq, epc) }
}

/// Return true if `pred` is true for a `throw` in `iseq`, given its throw state and the index just past it
fn iseq_any_throw(iseq: IseqPtr, pred: impl Fn(u32, u32) -> bool) -> bool {
    let encoded_size = unsafe { rb_iseq_encoded_size(iseq) };
    let mut insn_idx: u32 = 0;
    while insn_idx < encoded_size {
        let pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };
        let opcode = unsafe { rb_iseq_bare_opcode_at_pc(iseq, pc) } as u32;
        let next_idx = insn_idx + insn_len(opcode as usize);
        if opcode == YARVINSN_throw && pred(get_arg(pc, 0).as_u32(), next_idx) {
            return true;
        }
        insn_idx = next_idx;
    }
    false
}

/// Get YARV instruction argument
pub(crate) fn get_arg(pc: *const VALUE, arg_idx: isize) -> VALUE {
    unsafe { *(pc.offset(arg_idx + 1)) }
}

/// Compute YARV instruction index at relative offset
fn insn_idx_at_offset(idx: u32, offset: i64) -> u32 {
    ((idx as isize) + (offset as isize)) as u32
}

struct BytecodeInfo {
    jump_targets: Vec<u32>,
}

fn compute_bytecode_info(iseq: *const rb_iseq_t, opt_table: &[u32]) -> BytecodeInfo {
    let iseq_size = unsafe { get_iseq_encoded_size(iseq) };
    let mut insn_idx = 0;
    let mut jump_targets: HashSet<u32> = opt_table.iter().copied().collect();
    while insn_idx < iseq_size {
        // Get the current pc and opcode
        let pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };

        // Strip any ZJIT profiling instrumentation so we read the ISEQ's
        // original opcodes, mirroring the main translation loop. We map rather
        // than mutate the ISEQ because the caller must not dictate the profiling
        // policy of a callee it inlines. Only control-flow opcodes matter here
        // and those are never instrumented, but decoding both sites identically
        // keeps them from diverging.
        //
        // try_into() call below is unfortunate. Maybe pick i32 instead of usize for opcodes.
        let opcode: u32 = unsafe { rb_zjit_insn_to_bare_insn(rb_iseq_opcode_at_pc(iseq, pc)) }
            .try_into()
            .unwrap();
        insn_idx += insn_len(opcode as usize);
        match opcode {
            YARVINSN_branchunless | YARVINSN_jump | YARVINSN_branchif | YARVINSN_branchnil
            | YARVINSN_branchunless_without_ints | YARVINSN_jump_without_ints | YARVINSN_branchif_without_ints | YARVINSN_branchnil_without_ints => {
                let offset = get_arg(pc, 0).as_i64();
                jump_targets.insert(insn_idx_at_offset(insn_idx, offset));
            }
            YARVINSN_opt_new => {
                let offset = get_arg(pc, 1).as_i64();
                jump_targets.insert(insn_idx_at_offset(insn_idx, offset));
            }
            YARVINSN_leave | YARVINSN_opt_invokebuiltin_delegate_leave => {
                if insn_idx < iseq_size {
                    jump_targets.insert(insn_idx);
                }
            }
            _ => {}
        }
    }
    let mut result = jump_targets.into_iter().collect::<Vec<_>>();
    result.sort();
    BytecodeInfo { jump_targets: result }
}

#[derive(Debug, PartialEq, Clone, Copy)]
pub enum CallType {
    Splat,
    Kwarg,
    Tailcall,
}

#[derive(Clone, Debug, PartialEq)]
pub enum ParseError {
    /// Instruction index of the YARV instruction that underflowed the stack.
    StackUnderflow(YarvInsnIdx),
    MalformedIseq(u32), // insn_idx into iseq_encoded
    Validation(ValidationError),
    NotAllowed,
    DirectiveInduced,
}

/// Return the number of locals in the current ISEQ (includes parameters)
fn num_locals(iseq: *const rb_iseq_t) -> usize {
    (unsafe { get_iseq_body_local_table_size(iseq) }).to_usize()
}

/// Number of declared keyword parameters on the callee, or zero if the
/// callee does not accept any keywords.
fn callee_kw_num(iseq: *const rb_iseq_t) -> usize {
    if unsafe { rb_get_iseq_flags_has_kw(iseq) } {
        unsafe { rb_get_iseq_body_param_kw_num(iseq) as usize }
    } else {
        0
    }
}

/// Local table index of the hidden `kw_bits` storage slot used by
/// `checkkeyword`, or `None` when the callee has no keyword parameters.
fn callee_kw_bits_local_idx(iseq: *const rb_iseq_t) -> Option<usize> {
    if !unsafe { rb_get_iseq_flags_has_kw(iseq) } {
        return None;
    }

    Some(unsafe { rb_get_iseq_body_param_kw_bits_start(iseq) } as usize)
}

/// If we can't handle the type of send (yet), bail out.
fn unhandled_call_type(flags: u32) -> Result<(), CallType> {
    if (flags & VM_CALL_TAILCALL) != 0 { return Err(CallType::Tailcall); }
    Ok(())
}

/// If a given call to a c func uses overly complex arguments, then we won't specialize.
fn unspecializable_c_call_type(flags: u32) -> bool {
    ((flags & VM_CALL_KWARG) != 0) ||
    unspecializable_call_type(flags)
}

/// If a given call uses overly complex arguments, then we won't specialize.
fn unspecializable_call_type(flags: u32) -> bool {
    ((flags & VM_CALL_ARGS_SPLAT) != 0) ||
    ((flags & VM_CALL_KW_SPLAT) != 0) ||
    ((flags & VM_CALL_ARGS_BLOCKARG) != 0) ||
    ((flags & VM_CALL_FORWARDING) != 0)
}

/// We have IseqPayload, which keeps track of HIR Types in the interpreter, but this is not useful
/// or correct to query from inside the optimizer. Instead, ProfileOracle maps interpreter-recorded
/// type information onto the caller Function's HIR values at each Snapshot that represents a
/// profiled bytecode instruction.
#[derive(Debug)]
struct ProfileOracle {
    /// types maps Snapshot InsnIds to profiled type information for the HIR operands visible at
    /// that Snapshot. Inlined callees are translated directly into the caller, so their profile
    /// entries are already in caller InsnId space and can be appended without remapping.
    types: HashMap<InsnId, Vec<(InsnId, TypeDistributionSummary)>>,
}

impl ProfileOracle {
    fn new() -> Self {
        Self { types: Default::default() }
    }

    /// Look up profile entries for a Snapshot. Returns None when no profile data was recorded for
    /// the bytecode instruction represented by that Snapshot.
    fn get(&self, state: InsnId) -> Option<&[(InsnId, TypeDistributionSummary)]> {
        self.types.get(&state).map(|v| v.as_slice())
    }

    /// Map the interpreter-recorded types of the stack onto the HIR operands on our compile-time virtual stack.
    fn profile_stack(&mut self, snapshot: InsnId, state: &FrameState) {
        let iseq_insn_idx = state.insn_idx;
        let payload = get_or_create_iseq_payload(state.iseq);
        let Some(operand_types) = payload.profile.get_operand_types(iseq_insn_idx) else { return };
        let entry = self.types.entry(snapshot).or_default();
        // operand_types is always going to be <= stack size (otherwise it would have an underflow
        // at run-time) so use that to drive iteration.
        for (idx, insn_type_distribution) in operand_types.iter().rev().enumerate() {
            let insn = state.stack_topn(idx).expect("Unexpected stack underflow in profiling");
            entry.push((insn, TypeDistributionSummary::new(insn_type_distribution)))
        }
    }

    /// Map the interpreter-recorded types of self onto the HIR self
    fn profile_self(&mut self, snapshot: InsnId, state: &FrameState, self_param: InsnId) {
        let iseq_insn_idx = state.insn_idx;
        let payload = get_or_create_iseq_payload(state.iseq);
        let Some(operand_types) = payload.profile.get_operand_types(iseq_insn_idx) else { return };
        let entry = self.types.entry(snapshot).or_default();
        if operand_types.is_empty() {
           return;
        }
        let self_type_distribution = &operand_types[0];
        entry.push((self_param, TypeDistributionSummary::new(self_type_distribution)))
    }

    /// Append profile entries produced while translating an inlined callee. The callee was added
    /// directly to the caller Function, so Snapshot and operand InsnIds already refer to caller
    /// storage.
    fn append(&mut self, callee: &ProfileOracle) {
        for (snapshot, entries) in &callee.types {
            self.types.entry(*snapshot).or_default().extend(entries.iter().cloned());
        }
    }

    /// Copy every profile entry recorded for the `src` Snapshot to the `dst` Snapshot. Used when
    /// an instruction gets a fresh Snapshot for reasons unrelated to profiling, e.g. to carry a
    /// spilled-local set (see `spill_locals_for_block`).
    fn copy_entries(&mut self, src: InsnId, dst: InsnId) {
        let Some(entries) = self.types.get(&src).cloned() else { return };
        self.types.entry(dst).or_default().extend(entries);
    }

    /// Copy the profile entries recorded for the `src` Snapshot to the `dst` Snapshot, excluding
    /// entries for `exclude` (chased through guards). Used by polymorphic dispatch, where each
    /// refined arm gets a fresh Snapshot: the receiver must resolve from its refined type rather
    /// than the polymorphic profile, but the other operands' profiles should remain visible so
    /// argument-profile-dependent specializations (e.g. Array#[]) still apply.
    fn copy_entries_except(&mut self, src: InsnId, dst: InsnId, exclude: InsnId, fun: &Function) {
        let Some(entries) = self.types.get(&src) else { return };
        let exclude = fun.chase_insn(exclude);
        let filtered: Vec<_> = entries.iter()
            .filter(|(insn, _)| fun.chase_insn(*insn) != exclude)
            .cloned()
            .collect();
        if !filtered.is_empty() {
            self.types.insert(dst, filtered);
        }
    }

    /// Record `summary` as the profile of `insn` at the `snapshot` Snapshot.
    fn add_entry(&mut self, snapshot: InsnId, insn: InsnId, summary: TypeDistributionSummary) {
        self.types.entry(snapshot).or_default().push((insn, summary));
    }
}

/// The HIR builder splits polymorphic dispatch by receiver Type. Then, in type_specialize, we
/// optimize each (now Type-monomorphic) branch.
///
/// * class C branch
/// * String branch
///
/// This is fine for method sends, which only need the class (+ heap/immediate representation), but
/// for attr_reader, which is a method for reading ivars, we also need the shape. Even though
/// overall the shape is polymorphic, it might be monomorphic per branch. That is, we might only
/// see one C shape and one String shape. Therefore, we also return the `buckets` and use those to
/// rewrite profile information. A branch that still sees several shapes dispatches on them in
/// type_specialize.
///
/// This lets us fully optimize even polymorphic attr_reader.
fn polymorphic_arms(summary: &TypeDistributionSummary) -> Vec<(Type, Vec<ProfiledType>)> {
    let mut arms: Vec<(Type, Vec<ProfiledType>)> = Vec::with_capacity(summary.buckets().len());
    for &profiled_type in summary.buckets() {
        let expected = Type::from_profiled_type(profiled_type);
        match arms.iter_mut().find(|(ty, _)| ty.bit_equal(expected)) {
            Some((_, buckets)) => buckets.push(profiled_type),
            None => arms.push((expected, vec![profiled_type])),
        }
    }
    arms
}

/// The receiver profile of one of the [`polymorphic_arms`]: only the profiled types that take the
/// arm. They share a class, so they differ by shape (or by slot size).
fn polymorphic_arm_summary(buckets: &[ProfiledType]) -> TypeDistributionSummary {
    match buckets {
        &[profiled_type] => TypeDistributionSummary::monomorphic(profiled_type),
        _ => TypeDistributionSummary::polymorphic(buckets),
    }
}

fn invalidates_locals(opcode: u32, operands: *const VALUE) -> bool {
    match opcode {
        // Control-flow is non-leaf in the interpreter because it can execute arbitrary code on
        // interrupt. But in the JIT, we side-exit if there is a pending interrupt.
        YARVINSN_jump
        | YARVINSN_branchunless
        | YARVINSN_branchif
        | YARVINSN_branchnil
        | YARVINSN_jump_without_ints
        | YARVINSN_branchunless_without_ints
        | YARVINSN_branchif_without_ints
        | YARVINSN_branchnil_without_ints
        | YARVINSN_leave => false,
        // TODO(max): Read the invokebuiltin target from operands and determine if it's leaf
        _ => unsafe { !rb_zjit_insn_leaf(opcode as i32, operands) }
    }
}

/// The index of the self parameter in the HIR function
pub const SELF_PARAM_IDX: usize = 0;

/// Controls how an ISEQ's bytecode is added to HIR.
#[derive(Clone, Copy)]
enum AddIseqMode {
    Standalone,
    Inlined {
        return_block: BlockId,
        /// The caller's post-send `Snapshot`. Allows side-exits to restore the outer frame.
        caller: InsnId,
        /// Inlining depth of every frame emitted for the callee.
        depth: InlineDepth,
        /// The JIT entry index selected by the call site's argument count.
        jit_entry_idx: usize,
        /// The block the caller passed to this frame, if any.
        block: Option<BlockHandler>,
        /// For an inlined block, where `break` and non-local `return` can go.
        throw_targets: Option<InlinedBlockThrowTargets>,
    },
}

/// Result of populating a Function with HIR for an ISEQ.
struct AddIseqResult {
    /// The callee body entry block where the inlined callee body begins
    /// executing, populated only in inlined mode.
    ///
    /// `add_iseq_to_hir` slices the opt table to begin at the entry the call
    /// site's argument count selects. This is that entry's block.
    /// The value is `None` in standalone mode, as standalone has no single body entry
    /// block and wires its JIT entry blocks through `fun.jit_entry_blocks` instead.
    body_entry_block: Option<BlockId>,
    /// Profile oracle populated during compilation. The caller decides whether
    /// to assign it to `fun.profiles` (top-level) or append it to an existing
    /// oracle (inliner).
    profiles: ProfileOracle,
}

/// Compile ISEQ into High-level IR
pub fn iseq_to_hir(iseq: *const rb_iseq_t) -> Result<Function, ParseError> {
    if !ZJITState::can_compile_iseq(iseq) {
        return Err(ParseError::NotAllowed);
    }
    let payload = get_or_create_iseq_payload(iseq);
    let mut fun = Function::new(iseq);
    fun.was_invalidated_for_singleton_class_creation = payload.was_invalidated_for_singleton_class_creation;

    let result = add_iseq_to_hir(&mut fun, iseq, AddIseqMode::Standalone)?;
    fun.profiles = Some(result.profiles);

    if let Err(err) = crate::stats::trace_compile_phase("validate", || fun.validate()) {
        debug!("ZJIT: {err:?}: Initial HIR:\n{}", FunctionPrinter::without_snapshot(&fun));
        return Err(ParseError::Validation(err));
    }
    Ok(fun)
}

/// Populate `fun` with HIR translated from `iseq`. Used both for top-level
/// compilation (`iseq_to_hir`) and for inlining an ISEQ directly into a caller
/// (the method inliner).
///
/// When `mode` is `AddIseqMode::Standalone`, generate the interpreter entry
/// block and, for ISEQs that can be entered by JIT-to-JIT calls, a JIT entry
/// block for each opt-table entry, push the JIT entry
/// blocks onto `fun.jit_entry_blocks`, and run the post-translation passes
/// (`seal_entries`, `set_param_types`, `infer_types`) before returning. When
/// `mode` is `AddIseqMode::Inlined`, only the body blocks are produced and the
/// post-translation passes are skipped; the caller is expected to run them once
/// translation of all constituent ISEQs is complete.
///
/// In inlined mode, `YARVINSN_leave` emits a `Jump(return_block, [retval])`
/// instead of `Insn::Return { val }`. The inliner uses this to wire the
/// callee's return paths directly to a continuation block in the caller,
/// avoiding a second rewrite pass.
fn add_iseq_to_hir(
    fun: &mut Function,
    iseq: *const rb_iseq_t,
    mode: AddIseqMode,
) -> Result<AddIseqResult, ParseError> {
    let payload = get_or_create_iseq_payload(iseq);
    // An ISEQ that is bound to a cref again may run with another cref than the recorded one
    let cref = ZJITState::get_invariants().iseq_cref(iseq).filter(|_| !unsafe { rb_zjit_iseq_cref_rebound_p(iseq) });
    let mut profiles = ProfileOracle::new();

    // Build the initial FrameState for a block being translated. In inlined
    // mode it carries the caller's post-send Snapshot and this frame's depth;
    // because every Snapshot emitted for the callee is cloned from one of these
    // initial states, those values propagate to the whole inlined body without a
    // separate rewrite pass.
    fn new_frame_state(mode: AddIseqMode, iseq: IseqPtr) -> FrameState {
        match mode {
            AddIseqMode::Inlined { caller, depth, .. } => FrameState::inlined(iseq, caller, depth),
            AddIseqMode::Standalone => FrameState::new(iseq),
        }
    }

    // Compute a map of PC->Block by finding jump targets.
    //
    // Standalone compilation translates every opt-table entry because each is a
    // reachable JIT-to-JIT entrypoint. The inliner, by contrast, enters at a
    // single entry fixed by the call site's argument count. So, the entries before
    // it would run default-init code for optionals the caller already supplied.
    // Those entries are known to be unreachable so slicing them off here avoids
    // translating prologue blocks that would only be discarded later, rather
    // than emitting them and relying on a downstream pass to prune the dead CFG.
    let jit_entry_start = match mode {
        AddIseqMode::Standalone => 0,
        AddIseqMode::Inlined { jit_entry_idx, .. } => jit_entry_idx,
    };
    let jit_entry_insns = unsafe { iseq.opt_table_slice() }
        .get(jit_entry_start..)
        .expect("JIT entry index must be within the callee opt table")
        .iter().copied().map(VALUE::as_u32).collect::<Vec<_>>();
    // Check if the EP is escaped for the ISEQ from the beginning. We give up
    // optimizing locals in that case because they're shared with other frames.
    let ep_starts_escaped = iseq_ep_starts_escaped(iseq);
    // Check if the EP has been escaped at some point in the ISEQ. If it has, then we assume that
    // its EP is shared with other frames.
    let seen_ep_escape = iseq_seen_ep_escape(iseq);
    let ep_escaped = ep_starts_escaped || seen_ep_escape;

    let BytecodeInfo { jump_targets } = compute_bytecode_info(iseq, &jit_entry_insns);

    let compile_jit_entries = matches!(mode, AddIseqMode::Standalone) && iseq_supports_jit_entry(iseq);

    // Make all empty basic blocks. The ordering of the BBs matters for getting fallthrough jumps
    // in good places, but it's not necessary for correctness. TODO: Higher quality scheduling during lowering.
    let mut insn_idx_to_block = HashMap::new();
    // Materialize a block at each opt-table entry PC, placing each right after
    // its JIT-to-JIT entry block so fallthrough jumps land in good places.
    // Standalone mode emits a real JIT entry block per entry. Inlined mode emits
    // none here; only `body_entry_block` (the first sliced entry) is the inlined
    // body's entry, and the rest are default-init body blocks reached by
    // fallthrough.
    for insn_idx in jit_entry_insns.iter().copied() {
        if compile_jit_entries {
            let jit_entry_block = fun.new_block(insn_idx);
            fun.jit_entry_blocks.push(jit_entry_block);
        }
        insn_idx_to_block.entry(insn_idx).or_insert_with(|| fun.new_block(insn_idx));
    }
    // Make blocks for the rest of the jump targets
    for insn_idx in jump_targets {
        insn_idx_to_block.entry(insn_idx).or_insert_with(|| fun.new_block(insn_idx));
    }
    // Done, drop `mut`.
    let insn_idx_to_block = insn_idx_to_block;

    // The callee body entry block where the inlined callee body begins
    // executing. `jit_entry_insns` starts at the entry the call site selected
    // (since `opt_table_slice` was sliced above), so its first element is that entry.
    // Any later entries are the default-init blocks for the remaining unfilled
    // optionals, reached from this one by fallthrough rather than targeted directly.
    // Standalone compilation has no single body entry block, so it produces none.
    let body_entry_block = match mode {
        AddIseqMode::Standalone => None,
        AddIseqMode::Inlined { .. } => Some(insn_idx_to_block[&jit_entry_insns[0]]),
    };

    if matches!(mode, AddIseqMode::Standalone) {
        // Compile an entry_block for the interpreter
        compile_entry_block(fun, jit_entry_insns.as_slice(), &insn_idx_to_block);

        if compile_jit_entries {
            // Compile all JIT-to-JIT entry blocks
            for (jit_entry_idx, insn_idx) in jit_entry_insns.iter().enumerate() {
                let target_block = insn_idx_to_block.get(insn_idx)
                    .copied()
                    .expect("we make a block for each jump target and \
                             each entry in the ISEQ opt_table is a jump target");
                compile_jit_entry_block(fun, jit_entry_idx, target_block);
            }
        }
    }

    // Iteratively fill out basic blocks using a queue.
    // Each entry in the queue is a (num_locals, num_stack, block, insn_idx); we use these to fill
    // out maximal SSA basic blocks.
    // TODO(max): Basic block arguments at edges
    let mut queue = VecDeque::new();
    for &insn_idx in jit_entry_insns.iter() {
        queue.push_back((num_locals(iseq), /*num_stack=*/0, insn_idx_to_block[&insn_idx], insn_idx));
    }

    // Keep compiling blocks until the queue becomes empty
    let mut visited = HashSet::new();
    let iseq_size = unsafe { get_iseq_encoded_size(iseq) };
    while let Some((num_incoming_locals, num_incoming_stack, mut block, mut insn_idx)) = queue.pop_front() {
        // Compile each block only once
        if visited.contains(&block) { continue; }
        visited.insert(block);

        // Load basic block params first
        let mut self_param = fun.push_insn(block, Insn::Param);
        let mut state = {
            let mut result = new_frame_state(mode, iseq);
            for _ in 0..num_incoming_locals {
                result.locals.push(fun.push_insn(block, Insn::Param));
            }
            for _ in 0..num_incoming_stack {
                result.stack.push(fun.push_insn(block, Insn::Param));
            }
            result
        };

        // Start the block off with a Snapshot so that if we need to insert a new Guard later on
        // and we don't have a Snapshot handy, we can just iterate backward (at the earliest, to
        // the beginning of the block).
        fun.push_insn(block, Insn::Snapshot { state: Box::new(state.clone()) });
        while insn_idx < iseq_size {
            state.insn_idx = insn_idx as usize;
            // Get the current pc and opcode
            let pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };
            state.pc = pc;
            let exit_state = state.clone();

            let add_line_numbers = get_option!(dump_hir_map);
            if add_line_numbers {
                hir_comment!(fun, block, "Line {}", iseq_get_location(iseq, insn_idx));
            }

            // Strip any ZJIT profiling instrumentation so we read the ISEQ's original opcodes,
            // leaving trace variants intact for the handling below.
            // try_into() call below is unfortunate. Maybe pick i32 instead of usize for opcodes.
            let opcode: u32 = unsafe { rb_zjit_insn_to_bare_insn(rb_iseq_opcode_at_pc(iseq, pc)) }
                .try_into()
                .unwrap();

            // We add NoTracePoint patch points before every instruction that could be affected by TracePoint.
            // This ensures that if TracePoint is enabled, we can exit the generated code as fast as possible.
            unsafe extern "C" {
                fn rb_iseq_events(iseq: IseqPtr, pos: usize) -> rb_iseq_events_t;
            }
            let exit_id = fun.push_insn(block, Insn::Snapshot { state: Box::new(exit_state.clone()) });

            // If TracePoint has been enabled after we have collected profiles, we'll see
            // trace_getinstancevariable in the ISEQ. We have to treat it like getinstancevariable
            // for profiling purposes: there is no operand on the stack to look up; we have
            // profiled cfp->self.
            if opcode == YARVINSN_getinstancevariable || opcode == YARVINSN_trace_getinstancevariable {
                profiles.profile_self(exit_id, &exit_state, self_param);
            } else if opcode == YARVINSN_setinstancevariable || opcode == YARVINSN_trace_setinstancevariable {
                profiles.profile_self(exit_id, &exit_state, self_param);
            } else if opcode == YARVINSN_definedivar || opcode == YARVINSN_trace_definedivar {
                profiles.profile_self(exit_id, &exit_state, self_param);
            } else if opcode == YARVINSN_invokeblock || opcode == YARVINSN_trace_invokeblock {
                // Do nothing
            } else if opcode == YARVINSN_getblockparamproxy || opcode == YARVINSN_trace_getblockparamproxy {
                // Do nothing
            } else {
                profiles.profile_stack(exit_id, &exit_state);
            }

            if unsafe { rb_iseq_events(iseq, insn_idx as usize) } != 0 {
                fun.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoTracePoint, state: exit_id });
            }

            // Increment zjit_insn_count for each YARV instruction if --zjit-stats is enabled.
            if get_option!(stats) {
                fun.push_insn(block, Insn::IncrCounter(Counter::zjit_insn_count));
            }
            // Move to the next instruction to compile
            insn_idx += insn_len(opcode as usize);

            match opcode {
                YARVINSN_nop => {},
                YARVINSN_putnil => { state.stack_push(fun.push_insn(block, Insn::Const { val: Const::Value(Qnil) })); },
                YARVINSN_putobject => { state.stack_push(fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) })); },
                YARVINSN_putspecialobject => {
                    let value_type = SpecialObjectType::from(get_arg(pc, 0).as_u32());
                    let insn = if value_type == SpecialObjectType::VMCore {
                        Insn::Const { val: Const::Value(unsafe { rb_mRubyVMFrozenCore }) }
                    } else if value_type == SpecialObjectType::Unset {
                        Insn::Const { val: Const::Value(unsafe { rb_builtin_unset }) }
                    } else {
                        Insn::PutSpecialObject { value_type, state: exit_id }
                    };
                    state.stack_push(fun.push_insn(block, insn));
                }
                YARVINSN_dupstring => {
                    let val = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    let insn_id = fun.push_insn(block, Insn::StringCopy { val, chilled: false, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_dupchilledstring => {
                    let val = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    let insn_id = fun.push_insn(block, Insn::StringCopy { val, chilled: true, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_putself => { state.stack_push(self_param); }
                YARVINSN_intern => {
                    let val = state.stack_pop()?;
                    let insn_id = fun.push_insn(block, Insn::StringIntern { val, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_concatstrings => {
                    let count = get_arg(pc, 0).as_u32();
                    debug_assert!(count > 0, "concatstrings should have arguments");
                    let strings = state.stack_pop_n(count as usize)?;
                    let insn_id = fun.push_insn(block, Insn::StringConcat { strings, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_toregexp => {
                    // First arg contains the options (multiline, extended, ignorecase) used to create the regexp
                    let opt = get_arg(pc, 0).as_usize();
                    let count = get_arg(pc, 1).as_usize();
                    let values = state.stack_pop_n(count)?;
                    let insn_id = fun.push_insn(block, Insn::ToRegexp { opt, values, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_newarray => {
                    let count = get_arg(pc, 0).as_usize();
                    let elements = state.stack_pop_n(count)?;
                    state.stack_push(fun.push_insn(block, Insn::NewArray { elements, state: exit_id }));
                }
                YARVINSN_opt_newarray_send => {
                    let count = get_arg(pc, 0).as_usize();
                    let method = get_arg(pc, 1).as_u32();
                    let (bop, insn) = match method {
                        VM_OPT_NEWARRAY_SEND_MAX => {
                            let elements = state.stack_pop_n(count)?;
                            (BOP_MAX, Insn::ArrayMax { elements, state: exit_id })
                        }
                        VM_OPT_NEWARRAY_SEND_MIN => {
                            let elements = state.stack_pop_n(count)?;
                            (BOP_MIN, Insn::ArrayMin { elements, state: exit_id })
                        }
                        VM_OPT_NEWARRAY_SEND_HASH => {
                            let elements = state.stack_pop_n(count)?;
                            (BOP_HASH, Insn::ArrayHash { elements, state: exit_id })
                        }
                        VM_OPT_NEWARRAY_SEND_INCLUDE_P => {
                            let target = state.stack_pop()?;
                            let elements = state.stack_pop_n(count - 1)?;
                            (BOP_INCLUDE_P, Insn::ArrayInclude { elements, target, state: exit_id })
                        }
                        VM_OPT_NEWARRAY_SEND_PACK => {
                            let fmt = state.stack_pop()?;
                            let elements = state.stack_pop_n(count - 1)?;
                            (BOP_PACK, Insn::ArrayPackBuffer { elements, fmt, buffer: None, state: exit_id })
                        }
                        VM_OPT_NEWARRAY_SEND_PACK_BUFFER => {
                            let buffer = state.stack_pop()?;
                            let fmt = state.stack_pop()?;
                            let elements = state.stack_pop_n(count - 2)?;
                            (BOP_PACK, Insn::ArrayPackBuffer { elements, fmt, buffer: Some(buffer), state: exit_id })
                        }
                        _ => {
                            // Unknown opcode; side-exit into the interpreter
                            fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledNewarraySend(method)), recompile: None });
                            break;  // End the block
                        }
                    };
                    if !fun.guard_bop_not_redefined(block, ARRAY_REDEFINED_OP_FLAG, bop, exit_id) {
                        // If the basic operation is already redefined, we cannot optimize it.
                        break;  // End the block
                    }
                    state.stack_push(fun.push_insn(block, insn));
                }
                YARVINSN_duparray => {
                    let val = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    let insn_id = fun.push_insn(block, Insn::ArrayDup { val, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_opt_duparray_send => {
                    let ary = get_arg(pc, 0);
                    let method_id = get_arg(pc, 1).as_u64();
                    let argc = get_arg(pc, 2).as_usize();
                    if argc != 1 {
                        break;
                    }
                    let target = state.stack_pop()?;
                    let bop = match method_id {
                        x if x == ID!(include_p).0 => BOP_INCLUDE_P,
                        _ => {
                            fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledDuparraySend(method_id)), recompile: None });
                            break;
                        },
                    };
                    if !fun.guard_bop_not_redefined(block, ARRAY_REDEFINED_OP_FLAG, bop, exit_id) {
                        break;  // End the block
                    }
                    let insn_id = fun.push_insn(block, Insn::DupArrayInclude { ary, target, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_newhash => {
                    let count = get_arg(pc, 0).as_usize();
                    assert!(count % 2 == 0, "newhash count should be even");
                    let mut elements = vec![];
                    for _ in 0..(count/2) {
                        let value = state.stack_pop()?;
                        let key = state.stack_pop()?;
                        elements.push(value);
                        elements.push(key);
                    }
                    elements.reverse();
                    state.stack_push(fun.push_insn(block, Insn::NewHash { elements, state: exit_id }));
                }
                YARVINSN_duphash => {
                    let val = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    let insn_id = fun.push_insn(block, Insn::HashDup { val, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_splatarray => {
                    let flag = get_arg(pc, 0);
                    let result_must_be_mutable = flag.test();
                    let val = state.stack_pop()?;
                    let obj = if result_must_be_mutable {
                        fun.push_insn(block, Insn::ToNewArray { val, state: exit_id })
                    } else {
                        fun.push_insn(block, Insn::ToArray { val, state: exit_id })
                    };
                    state.stack_push(obj);
                }
                YARVINSN_splatkw => {
                    let block_val = state.stack_pop()?;
                    let hash = state.stack_pop()?;
                    // In splatkw insn:
                    //   if (NIL_P(hash)) {
                    //       obj = Qnil;
                    //   }
                    //   else {
                    //       obj = rb_to_hash_type(hash);
                    //   }
                    // Do the same here except just guard that it's a Hash instead of converting.

                    let is_nil_block = fun.new_block(insn_idx);
                    let is_not_nil_block = fun.new_block(insn_idx);
                    let join_block = fun.new_block(insn_idx);
                    let obj = fun.push_insn(join_block, Insn::Param);
                    fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                        val: hash,
                        expected: types::NilClass,
                        if_true: BranchEdge { target: is_nil_block, args: vec![] },
                        if_false: BranchEdge { target: is_not_nil_block, args: vec![] },
                    })));

                    // is_nil_block
                    let refined = fun.push_insn(is_nil_block, Insn::RefineType { val: hash, new_type: types::NilClass });
                    fun.push_insn(is_nil_block, Insn::Jump(BranchEdge { target: join_block, args: vec![refined] }));

                    // is_not_nil_block
                    let guarded = fun.push_insn(is_not_nil_block, Insn::GuardType { val: hash, guard_type: types::Hash, state: exit_id, recompile: None });
                    fun.push_insn(is_not_nil_block, Insn::Jump(BranchEdge { target: join_block, args: vec![guarded] }));

                    // join_block
                    block = join_block;

                    state.stack_push(obj);
                    state.stack_push(block_val);
                }
                YARVINSN_concattoarray => {
                    let right = state.stack_pop()?;
                    let left = state.stack_pop()?;
                    let right_array = fun.push_insn(block, Insn::ToArray { val: right, state: exit_id });
                    fun.push_insn(block, Insn::ArrayExtend { left, right: right_array, state: exit_id });
                    state.stack_push(left);
                }
                YARVINSN_pushtoarray => {
                    let count = get_arg(pc, 0).as_usize();
                    let vals = state.stack_pop_n(count)?;
                    let array = state.stack_pop()?;
                    fun.guard_not_frozen(block, array, exit_id);
                    for val in vals.into_iter() {
                        fun.push_insn(block, Insn::ArrayPush { array, val, state: exit_id });
                    }
                    state.stack_push(array);
                }
                YARVINSN_putobject_INT2FIX_0_ => {
                    state.stack_push(fun.push_insn(block, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(0)) }));
                }
                YARVINSN_putobject_INT2FIX_1_ => {
                    state.stack_push(fun.push_insn(block, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(1)) }));
                }
                YARVINSN_defined => {
                    // (rb_num_t op_type, VALUE obj, VALUE pushval)
                    let op_type: defined_type = get_arg(pc, 0).as_usize().try_into().unwrap();
                    let obj = get_arg(pc, 1);
                    let pushval = get_arg(pc, 2);
                    let v = state.stack_pop()?;
                    let local_iseq = unsafe { rb_get_iseq_body_local_iseq(iseq) };
                    let insn = if op_type == DEFINED_YIELD && unsafe { rb_get_iseq_body_type(local_iseq) } != ISEQ_TYPE_METHOD {
                        // `yield` goes to the block handler stowed in the "local" iseq which is
                        // the current iseq or a parent. Only the "method" iseq type can be passed a
                        // block handler. (e.g. `yield` in the top level script is a syntax error.)
                        //
                        // Similar to gen_is_block_given
                        Insn::Const { val: Const::Value(Qnil) }
                    } else {
                        if op_type == DEFINED_YIELD && local_iseq == iseq && matches!(mode, AddIseqMode::Inlined { .. }) {
                            // If we are inlining a method that has a block (literal blockiseq or
                            // a &proc argument), we can fold Defined(DEFINED_YIELD).
                            // This doesn't apply to inlined blocks (local_iseq != iseq), whose `yield` goes to the
                            // block of the enclosing method frame instead of a block passed to the inlined frame.
                            let has_block = matches!(mode, AddIseqMode::Inlined { block: Some(_), .. });
                            if has_block {
                                Insn::Const { val: Const::Value(pushval) }
                            } else {
                                Insn::Const { val: Const::Value(Qnil) }
                            }
                        } else {
                            // For DEFINED_YIELD, codegen materializes the local EP inline (similar to
                            // gen_is_block_given) to check for a block handler. Precompute the lexical
                            // distance from this iseq up to local_iseq so codegen does not have to
                            // walk the parent chain. Any DEFINED_YIELD reaching this branch has a
                            // method local_iseq by construction -- the above branch has already
                            // diverted the non-method case to Qnil.
                            let lep_level = if op_type == DEFINED_YIELD {
                                get_lvar_level(iseq)
                            } else {
                                0
                            };
                            Insn::Defined { op_type, obj, pushval, v, lep_level, state: exit_id }
                        }
                    };
                    state.stack_push(fun.push_insn(block, insn));
                }
                YARVINSN_definedivar => {
                    // (ID id, IVC ic, VALUE pushval)
                    let id = ID(get_arg(pc, 0).as_u64());
                    let pushval = get_arg(pc, 2);
                    fn can_optimize(profiled_type: ProfiledType) -> Option<ShapeId> {
                        // Runtime immediates cannot pass the HeapBasicObject guard, so don't
                        // generate unreachable shape branches for profiled immediate buckets.
                        if profiled_type.flags().is_immediate() { return None; }
                        // Class/module/T_DATA ivars use different storage rules.
                        // Let the fallthrough DefinedIvar handle these.
                        if !profiled_type.flags().is_t_object() { return None; }
                        let profiled_shape = profiled_type.shape();
                        assert!(profiled_shape.is_valid());
                        // Too-complex shapes use hash tables for ivars;
                        // rb_shape_get_iv_index doesn't work for them.
                        // Let the fallthrough DefinedIvar handle these.
                        if profiled_shape.is_complex() { return None; }
                        Some(profiled_shape)
                    }
                    if let Some(summary) = fun.polymorphic_summary(&profiles, self_param, exit_id) {
                        self_param = fun.push_insn(block, Insn::GuardType { val: self_param, guard_type: types::HeapBasicObject, state: exit_id, recompile: None });
                        let join_block = fun.new_block(insn_idx);
                        let join_param = fun.push_insn(join_block, Insn::Param);
                        // Dedup by expected shape so objects with different classes but the
                        // same shape can share code.
                        let mut seen_shape = Vec::with_capacity(summary.buckets().len());
                        for &profiled_type in summary.buckets() {
                            let Some(profiled_shape) = can_optimize(profiled_type) else { continue };
                            if seen_shape.contains(&profiled_shape) { continue; }
                            seen_shape.push(profiled_shape);
                            let actual_shape = fun.load_shape(block, self_param);
                            // The expected shape can change over run, so we put it
                            // as a pointer to keep it stable in snapshot tests.
                            let expected_shape = fun.push_insn(block, Insn::Const { val: Const::CShape(profiled_shape) });
                            let has_shape = fun.push_insn(block, Insn::IsBitEqual { left: actual_shape, right: expected_shape });
                            let iftrue_block = fun.new_block(insn_idx);
                            let target = BranchEdge { target: iftrue_block, args: vec![] };
                            let fall_through = fun.new_block(insn_idx);

                            fun.push_insn(block, Insn::CondBranch { val: has_shape,
                                if_true: target,
                                if_false: BranchEdge { target: fall_through, args: vec![] }
                            });

                            block = fall_through;
                            let mut ivar_index: attr_index_t = 0;
                            let result = if unsafe { rb_shape_get_iv_index(profiled_shape.0, id, &mut ivar_index) } {
                                fun.push_insn(iftrue_block, Insn::Const { val: Const::Value(pushval) })
                            } else {
                                fun.push_insn(iftrue_block, Insn::Const { val: Const::Value(Qnil) })
                            };
                            fun.push_insn(iftrue_block, Insn::Jump(BranchEdge { target: join_block, args: vec![result] }));
                        }
                        // In the fallthrough case, do a generic interpreter definedivar and then join.
                        let result = fun.push_insn(block, Insn::DefinedIvar { self_val: self_param, id, pushval, state: exit_id });
                        fun.push_insn(block, Insn::Jump(BranchEdge { target: join_block, args: vec![result] }));
                        state.stack_push(join_param);
                        block = join_block;
                    } else {
                        if let Some(profiled_shape) = (if fun.policy.no_side_exits { None } else { Some(true) })
                            .and_then(|_| fun.monomorphic_summary(&profiles, self_param, exit_id))
                            .and_then(can_optimize) {
                            self_param = fun.guard_heap(block, self_param, exit_id);
                            let shape = fun.load_shape(block, self_param);
                            fun.guard_shape(block, shape, profiled_shape, exit_id, Some(Recompile));
                            let mut ivar_index: attr_index_t = 0;
                            let result = if unsafe { rb_shape_get_iv_index(profiled_shape.0, id, &mut ivar_index) } {
                                fun.push_insn(block, Insn::Const { val: Const::Value(pushval) })
                            } else {
                                // If there is no IVAR index, then the ivar was undefined when we
                                // entered the compiler.  That means we can just return nil for this
                                // shape + iv name
                                fun.push_insn(block, Insn::Const { val: Const::Value(Qnil) })
                            };
                            state.stack_push(result);
                        } else {
                            state.stack_push(fun.push_insn(block, Insn::DefinedIvar { self_val: self_param, id, pushval, state: exit_id }));
                        }
                    }
                }
                YARVINSN_checkkeyword => {
                    // When a keyword is unspecified past index 32, a hash will be used instead.
                    // This can only happen in iseqs taking more than 32 keywords.
                    // In this case, we side exit to the interpreter.
                    if unsafe { rb_get_iseq_body_param_kw_num(iseq) >= VM_KW_SPECIFIED_BITS_MAX.try_into().unwrap() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::TooManyKeywordParameters), recompile: None });
                        break;
                    }
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let index = get_arg(pc, 1).as_u64();
                    let index: u8 = index.try_into().map_err(|_| ParseError::MalformedIseq(insn_idx))?;
                    // Use FrameState to get kw_bits when possible, just like getlocal_WC_0.
                    let val = if ep_escaped {
                        let ep = fun.get_ep(block, 0);
                        fun.get_local_from_ep(block, iseq, ep, ep_offset, 0, types::BasicObject)
                    } else {
                        state.getlocal(ep_offset)
                    };
                    state.stack_push(fun.push_insn(block, Insn::FixnumBitCheck { val, index }));
                }
                YARVINSN_checkmatch => {
                    let flag = get_arg(pc, 0).as_u32();
                    let pattern = state.stack_pop()?;
                    let target = state.stack_pop()?;
                    let result = fun.push_insn(block, Insn::CheckMatch { target, pattern, flag, state: exit_id });
                    state.stack_push(result);
                }
                YARVINSN_getconstant => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let allow_nil = state.stack_pop()?;
                    let klass = state.stack_pop()?;
                    let result = fun.push_insn(block, Insn::GetConstant { klass, id, allow_nil, state: exit_id });
                    state.stack_push(result);
                }
                YARVINSN_opt_getconstant_path => {
                    let ic: *const iseq_inline_constant_cache = get_arg(pc, 0).as_ptr();
                    let const_path = unsafe { (*ic).const_path };
                    let ice = unsafe { (*ic).entry };
                    let can_fold = !ice.is_null()
                        && unsafe { (*ice).ic_cref }.is_null()
                        && (unsafe { rb_jit_constcache_shareable(ice) } || fun.assume_single_ractor_mode(block, exit_id));
                    let result = if can_fold {
                        // Invalidate output code on any constant writes associated with constants
                        // referenced after the PatchPoint.
                        fun.push_insn(block, Insn::PatchPoint { invariant: Invariant::StableConstantNames { const_path, cref }, state: exit_id });
                        fun.push_insn(block, Insn::Const { val: Const::Value(unsafe { (*ice).value }) })
                    } else {
                        fun.push_insn(block, Insn::GetConstantPath { ic, state: exit_id })
                    };
                    state.stack_push(result);

                    // Check for `::RubyVM::ZJIT` for directives
                    unsafe {
                        let mut segments = [ID(0); 3 /* expected segment length */];
                        for (segment, id) in segments.iter_mut().zip(const_path_ids(const_path)) {
                            *segment = id;
                        }
                        if const_path_absolute_p(const_path) && [ID!(RubyVM), ID!(ZJIT), ID(0)] == segments {
                            let ruby_vm_mod = rb_const_lookup(rb_cObject, ID!(RubyVM));
                            if !ruby_vm_mod.is_null() && (*ruby_vm_mod).value == rb_cRubyVM {
                                let zjit_module = VALUE(state::ZJIT_MODULE.load(Ordering::Relaxed));
                                let lookedup_module = rb_const_lookup(rb_cRubyVM, ID!(ZJIT));
                                if !lookedup_module.is_null() && (*lookedup_module).value == zjit_module {
                                    fun.insn_types[result] = Type::from_value(zjit_module);
                                }
                            }
                        }
                    }
                }
                YARVINSN_once => {
                    let iseq: *const rb_iseq_t = get_arg(pc, 0).as_ptr();
                    let once_storage: VALUE = get_arg(pc, 1);
                    debug_assert!(!iseq.is_null());
                    let mut value = Qnil;
                    if unsafe { rb_vm_once_done_value(once_storage, &mut value) } {
                        let val = fun.push_insn(block, Insn::Const { val: Const::Value(value) });
                        state.stack_push(val);
                    } else {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::OnceNotDone), recompile: Some(Recompile) });
                        break;  // End the block
                    }
                }
                YARVINSN_branchunless | YARVINSN_branchunless_without_ints => {
                    let offset = get_arg(pc, 0).as_i64();
                    if opcode == YARVINSN_branchunless && offset < 0 {
                        fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                    }
                    let val = state.stack_pop()?;
                    let target_idx = insn_idx_at_offset(insn_idx, offset);
                    let target = insn_idx_to_block[&target_idx];
                    let nil_false_type = types::Falsy;
                    let nil_false = fun.push_insn(block, Insn::RefineType { val, new_type: nil_false_type });
                    let mut iffalse_state = state.clone();
                    iffalse_state.replace(val, nil_false);
                    let fall_through = fun.new_block(insn_idx);

                    fun.push_insn(block, Insn::CondBranchTest {
                        val,
                        if_true: BranchEdge { target: fall_through, args: vec![] },
                        if_false: BranchEdge { target, args: iffalse_state.as_args(self_param) }
                    });

                    block = fall_through;

                    let not_nil_false_type = types::Truthy;
                    let not_nil_false = fun.push_insn(block, Insn::RefineType { val, new_type: not_nil_false_type });
                    state.replace(val, not_nil_false);
                    queue.push_back((state.locals.len(), state.stack_size(), target, target_idx));
                }
                YARVINSN_branchif | YARVINSN_branchif_without_ints => {
                    let offset = get_arg(pc, 0).as_i64();
                    if opcode == YARVINSN_branchif && offset < 0 {
                        fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                    }
                    let val = state.stack_pop()?;
                    let target_idx = insn_idx_at_offset(insn_idx, offset);
                    let target = insn_idx_to_block[&target_idx];
                    let not_nil_false_type = types::Truthy;
                    let not_nil_false = fun.push_insn(block, Insn::RefineType { val, new_type: not_nil_false_type });
                    let mut iftrue_state = state.clone();
                    iftrue_state.replace(val, not_nil_false);

                    let fall_through = fun.new_block(insn_idx);

                    fun.push_insn(block, Insn::CondBranchTest {
                        val,
                        if_true: BranchEdge { target, args: iftrue_state.as_args(self_param) },
                        if_false: BranchEdge { target: fall_through, args: vec![] }
                    });

                    block = fall_through;

                    let nil_false_type = types::Falsy;
                    let nil_false = fun.push_insn(block, Insn::RefineType { val, new_type: nil_false_type });
                    state.replace(val, nil_false);
                    queue.push_back((state.locals.len(), state.stack_size(), target, target_idx));
                }
                YARVINSN_branchnil | YARVINSN_branchnil_without_ints => {
                    let offset = get_arg(pc, 0).as_i64();
                    if opcode == YARVINSN_branchnil && offset < 0 {
                        fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                    }
                    let val = state.stack_pop()?;
                    let target_idx = insn_idx_at_offset(insn_idx, offset);
                    let target = insn_idx_to_block[&target_idx];
                    let nil = fun.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
                    let mut iftrue_state = state.clone();
                    iftrue_state.replace(val, nil);

                    let fall_through = fun.new_block(insn_idx);

                    fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                        val,
                        expected: types::NilClass,
                        if_true: BranchEdge { target, args: iftrue_state.as_args(self_param) },
                        if_false: BranchEdge { target: fall_through, args: vec![] }
                    })));

                    block = fall_through;
                    let new_type = types::NotNil;
                    let not_nil = fun.push_insn(block, Insn::RefineType { val, new_type });
                    state.replace(val, not_nil);
                    queue.push_back((state.locals.len(), state.stack_size(), target, target_idx));
                }
                YARVINSN_opt_case_dispatch => {
                    // TODO: Some keys are visible at compile time, so in the future we can
                    // compile jump targets for certain cases
                    // Pop the key from the stack and fallback to the === branches for now
                    state.stack_pop()?;
                }
                YARVINSN_opt_new => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let dst = get_arg(pc, 1).as_i64();

                    // Check if #new resolves to rb_class_new_instance_pass_kw.
                    // TODO: Guard on a profiled class and add a patch point for #new redefinition
                    let argc = crate::profile::num_arguments_on_stack(cd);
                    let ci = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(ci) };
                    assert_eq!(flags & VM_CALL_ARGS_BLOCKARG, 0);
                    let val = state.stack_topn(argc)?;
                    let test_id = fun.push_insn(block, Insn::IsMethodCfunc { val, cd, cfunc: rb_class_new_instance_pass_kw as *const u8, state: exit_id });

                    // Jump to the fallback block if it's not the expected function.
                    // Skip CheckInterrupts since the #new call will do it very soon anyway.
                    let target_idx = insn_idx_at_offset(insn_idx, dst);
                    let target = insn_idx_to_block[&target_idx];
                    let fall_through = fun.new_block(insn_idx);
                    fun.push_insn(block, Insn::CondBranch {
                        val: test_id,
                        if_true: BranchEdge { target: fall_through, args: vec![] },
                        if_false: BranchEdge { target, args: state.as_args(self_param) }
                    });
                    block = fall_through;
                    queue.push_back((state.locals.len(), state.stack_size(), target, target_idx));

                    // Move on to the fast path
                    let insn_id = fun.push_insn(block, Insn::ObjectAlloc { val, state: exit_id });
                    state.stack_setn(argc, insn_id);
                    state.stack_setn(argc + 1, insn_id);
                }
                YARVINSN_jump | YARVINSN_jump_without_ints => {
                    let offset = get_arg(pc, 0).as_i64();
                    if opcode == YARVINSN_jump && offset < 0 {
                        fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                    }
                    let target_idx = insn_idx_at_offset(insn_idx, offset);
                    let target = insn_idx_to_block[&target_idx];
                    let _branch_id = fun.push_insn(block, Insn::Jump(
                        BranchEdge { target, args: state.as_args(self_param) }
                    ));
                    queue.push_back((state.locals.len(), state.stack_size(), target, target_idx));
                    break;  // Don't enqueue the next block as a successor
                }
                opcode @ (YARVINSN_getlocal | YARVINSN_getlocal_WC_0 | YARVINSN_getlocal_WC_1) => {
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let level = match opcode {
                        YARVINSN_getlocal => get_arg(pc, 1).as_u32(),
                        YARVINSN_getlocal_WC_0 => 0,
                        YARVINSN_getlocal_WC_1 => 1,
                        _ => unreachable!()
                    };

                    if level != 0 {
                        // Load local from EP; no change to FrameState as it describes level 0.
                        let ep = fun.get_ep(block, level);
                        let val = fun.get_local_from_ep(block, iseq, ep, ep_offset, level, types::BasicObject);
                        state.stack_push(val);
                    } else if ep_escaped {
                        assert!(level == 0); // from place in decision tree
                        // Read the local using EP
                        let ep = fun.get_ep(block, 0);
                        let val = fun.get_local_from_ep(block, iseq, ep, ep_offset, 0, types::BasicObject);
                        state.setlocal(ep_offset, val); // remember the result to spill on side-exits
                        state.stack_push(val);
                    } else {
                        assert!(level == 0); // from place in decision tree
                        let val = state.getlocal(ep_offset);
                        state.stack_push(val);
                    }
                }
                opcode @ (YARVINSN_setlocal | YARVINSN_setlocal_WC_0 | YARVINSN_setlocal_WC_1) => {
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let level = match opcode {
                        YARVINSN_setlocal => get_arg(pc, 1).as_u32(),
                        YARVINSN_setlocal_WC_0 => 0,
                        YARVINSN_setlocal_WC_1 => 1,
                        _ => unreachable!(),
                    };
                    let val = state.stack_pop()?;

                    if level != 0 {
                        fun.push_insn(block, Insn::SetLocal { val, ep_offset, level, state: exit_id });
                    } else if ep_escaped {
                        assert!(level == 0); // from place in decision tree
                        // Write the local using EP
                        fun.push_insn(block, Insn::SetLocal { val, ep_offset, level: 0, state: exit_id });
                        state.setlocal(ep_offset, val);
                    } else {
                        assert!(level == 0);  // from place in decision tree
                        assert!(!ep_escaped); // from place in decision tree
                        state.setlocal(ep_offset, val);
                    }
                }
                YARVINSN_setblockparam => {
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let level = get_arg(pc, 1).as_u32();
                    let val = state.stack_pop()?;
                    fun.push_insn(block, Insn::SetLocal { val, ep_offset, level, state: exit_id });
                    if level == 0 {
                        state.setlocal(ep_offset, val);
                    }
                    let ep = fun.get_ep(block, level);
                    let flags = fun.load_ep_env_field(block, ep, EnvField::Flags, types::CInt64);
                    let modified_flag = fun.push_insn(block, Insn::Const {
                        val: Const::CInt64(VM_FRAME_FLAG_MODIFIED_BLOCK_PARAM.into()),
                    });
                    let modified = fun.push_insn(block, Insn::IntOr { left: flags, right: modified_flag });
                    fun.store_ep_env_field(block, ep, EnvField::Flags, modified);
                }
                YARVINSN_getblockparamproxy => {
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let level = get_arg(pc, 1).as_u32();
                    let branch_insn_idx = exit_state.insn_idx as u32;

                    // `getblockparamproxy` has two semantic paths:
                    // - modified: return the already-materialized block local from EP
                    // - unmodified: inspect the block handler and produce proxy/nil/proc
                    let modified_block = fun.new_block(branch_insn_idx);
                    let unmodified_block = fun.new_block(branch_insn_idx);
                    let join_block = fun.new_block(insn_idx);
                    let join_result = fun.push_insn(join_block, Insn::Param);
                    let join_local = if level == 0 { Some(fun.push_insn(join_block, Insn::Param)) } else { None };

                    let ep = fun.get_ep(block, level);
                    let flags = fun.load_ep_flags(block, ep);
                    let is_modified = fun.push_insn(block, Insn::IsBlockParamModified { flags });

                    fun.push_insn(block, Insn::CondBranch {
                        val: is_modified,
                        if_true: BranchEdge { target: modified_block, args: vec![] },
                        if_false: BranchEdge { target: unmodified_block, args: vec![] }
                    });

                    // Push modified block: load the block local via EP.
                    let modified_val = fun.get_local_from_ep(modified_block, iseq, ep, ep_offset, level, types::BasicObject);
                    let mut modified_args = vec![modified_val];
                    if level == 0 { modified_args.push(modified_val); }
                    fun.push_insn(modified_block, Insn::Jump(BranchEdge { target: join_block, args: modified_args }));

                    let original_local = if level == 0 { Some(state.getlocal(ep_offset)) } else { None };
                    // `block_handler & 1 == 1` accepts both ISEQ (0b01) and ifunc
                    // (0b11) handlers. Keep a compile-time check that this shortcut
                    // does not accidentally accept symbol block handlers.
                    const _: () = assert!(RUBY_SYMBOL_FLAG & 1 == 0, "guard below rejects symbol block handlers");

                    let jump_to_join_block = |fun: &mut Function, from: BlockId, val: InsnId| {
                        let mut args = vec![val];
                        if let Some(local) = original_local { args.push(local); }
                        fun.push_insn(from, Insn::Jump(BranchEdge { target: join_block, args }));
                    };

                    // When inlining a method that the caller passed a literal block to, this frame's
                    // block handler is known at compile time to be an ISEQ block, so the unmodified
                    // path always produces the proxy. Skip loading and type-checking the block handler.
                    // TODO(max): Allow level>0 for inlined blocks
                    if level == 0 && matches!(mode, AddIseqMode::Inlined { block: Some(BlockHandler::BlockIseq(_)), .. }) {
                        // TODO(Shopify/ruby#753): GC root, so we should be able to avoid unnecessary GC tracing
                        let proxy_val = fun.push_insn(unmodified_block, Insn::Const { val: Const::Value(unsafe { rb_block_param_proxy }) });
                        jump_to_join_block(fun, unmodified_block, proxy_val);
                    } else {
                        // Load a block_handler, which can be proxy to ISEQ/ifunc, nil, Proc, or something else.
                        let block_handler = fun.load_ep_env_field(unmodified_block, ep, EnvField::Specval, types::CInt64);

                        // Handle two cases that use a tagged pointer:
                        //   VM_BH_ISEQ_BLOCK_P(): block_handler & 0x03 == 0x01
                        //   VM_BH_IFUNC_P():      block_handler & 0x03 == 0x03
                        // So to check for either of those cases we can use: val & 0x1 == 0x1
                        let iseq_or_ifunc_block = fun.new_block(branch_insn_idx);
                        let nil_check_block = fun.new_block(branch_insn_idx);
                        let tag_mask = fun.push_insn(unmodified_block, Insn::Const { val: Const::CInt64(0x1) });
                        let tag_bits = fun.push_insn(unmodified_block, Insn::IntAnd { left: block_handler, right: tag_mask });
                        let is_iseq_or_ifunc = fun.push_insn(unmodified_block, Insn::IsBitEqual { left: tag_bits, right: tag_mask });
                        fun.push_insn(unmodified_block, Insn::CondBranch {
                            val: is_iseq_or_ifunc,
                            if_true: BranchEdge { target: iseq_or_ifunc_block, args: vec![] },
                            if_false: BranchEdge { target: nil_check_block, args: vec![] },
                        });
                        // TODO(Shopify/ruby#753): GC root, so we should be able to avoid unnecessary GC tracing
                        let proxy_val = fun.push_insn(iseq_or_ifunc_block, Insn::Const { val: Const::Value(unsafe { rb_block_param_proxy }) });
                        jump_to_join_block(fun, iseq_or_ifunc_block, proxy_val);

                        // Handle VM_BLOCK_HANDLER_NONE: the block param is nil.
                        let nil_block = fun.new_block(branch_insn_idx);
                        let sym_or_proc_block = fun.new_block(branch_insn_idx);
                        let none_handler = fun.push_insn(nil_check_block, Insn::Const { val: Const::CInt64(VM_BLOCK_HANDLER_NONE.into()) });
                        let is_none = fun.push_insn(nil_check_block, Insn::IsBitEqual { left: block_handler, right: none_handler });
                        fun.push_insn(nil_check_block, Insn::CondBranch {
                            val: is_none,
                            if_true: BranchEdge { target: nil_block, args: vec![] },
                            if_false: BranchEdge { target: sym_or_proc_block, args: vec![] },
                        });
                        let nil_val = fun.push_insn(nil_block, Insn::Const { val: Const::Value(Qnil) });
                        jump_to_join_block(fun, nil_block, nil_val);

                        // Prepare blocks for other cases: Everything left is a symbol or a Proc block handler.
                        let sym_block = fun.new_block(branch_insn_idx);
                        let dynsym_check_block = fun.new_block(branch_insn_idx);
                        let proc_block = fun.new_block(branch_insn_idx);

                        // RB_STATIC_SYM_P(): (block_handler & 0xff) == RUBY_SYMBOL_FLAG
                        let sym_mask = fun.push_insn(sym_or_proc_block, Insn::Const { val: Const::CInt64((1 << RUBY_SPECIAL_SHIFT) - 1) });
                        let sym_bits = fun.push_insn(sym_or_proc_block, Insn::IntAnd { left: block_handler, right: sym_mask });
                        let sym_flag = fun.push_insn(sym_or_proc_block, Insn::Const { val: Const::CInt64(RUBY_SYMBOL_FLAG.into()) });
                        let is_static_sym = fun.push_insn(sym_or_proc_block, Insn::IsBitEqual { left: sym_bits, right: sym_flag });
                        fun.push_insn(sym_or_proc_block, Insn::CondBranch {
                            val: is_static_sym,
                            if_true: BranchEdge { target: sym_block, args: vec![] },
                            if_false: BranchEdge { target: dynsym_check_block, args: vec![] },
                        });

                        // RB_DYNAMIC_SYM_P(): a dynamic symbol or a Proc is a heap object, so its builtin type can be read from the RBasic flags.
                        let rbasic_flags = fun.load_rbasic_flags(dynsym_check_block, block_handler);
                        let t_mask = fun.push_insn(dynsym_check_block, Insn::Const { val: Const::CUInt64(RUBY_T_MASK.into()) });
                        let t_bits = fun.push_insn(dynsym_check_block, Insn::IntAnd { left: rbasic_flags, right: t_mask });
                        let t_symbol = fun.push_insn(dynsym_check_block, Insn::Const { val: Const::CUInt64(RUBY_T_SYMBOL.into()) });
                        let is_dynamic_sym = fun.push_insn(dynsym_check_block, Insn::IsBitEqual { left: t_bits, right: t_symbol });
                        fun.push_insn(dynsym_check_block, Insn::CondBranch {
                            val: is_dynamic_sym,
                            if_true: BranchEdge { target: sym_block, args: vec![] },
                            if_false: BranchEdge { target: proc_block, args: vec![] },
                        });

                        // block_handler_type_symbol: Let SymToProc call rb_sym_to_proc() and memoize the result in EP.
                        let sym_val = fun.push_insn(sym_block, Insn::SymToProc { ep_offset, level, state: exit_id });
                        // Unlike the branches above, this wrote the Proc to the EP local.
                        let mut sym_args = vec![sym_val];
                        if level == 0 { sym_args.push(sym_val); }
                        fun.push_insn(sym_block, Insn::Jump(BranchEdge { target: join_block, args: sym_args }));

                        // block_handler_type_proc: VM_BH_TO_PROC() is an identity cast, so no C call is needed.
                        let proc_val = fun.load_ep_env_field(proc_block, ep, EnvField::Specval, types::BasicObject);
                        jump_to_join_block(fun, proc_block, proc_val);
                    }

                    if let Some(local_param) = join_local {
                        state.setlocal(ep_offset, local_param);
                    }
                    state.stack_push(join_result);
                    block = join_block;
                }
                YARVINSN_getblockparam => {
                    let ep_offset = LocalEPOffset::from_insn_arg(pc, 0);
                    let level = get_arg(pc, 1).as_u32();
                    let branch_insn_idx = exit_state.insn_idx as u32;

                    // If the block param is already a Proc (modified), read it from EP.
                    // Otherwise, convert it to a Proc and store it to EP.
                    let modified_block = fun.new_block(branch_insn_idx);
                    let unmodified_block = fun.new_block(branch_insn_idx);
                    let join_block = fun.new_block(insn_idx);
                    let join_param = fun.push_insn(join_block, Insn::Param);

                    let ep = fun.get_ep(block, level);
                    let flags = fun.load_ep_flags(block, ep);
                    let is_modified = fun.push_insn(block, Insn::IsBlockParamModified { flags });

                    fun.push_insn(block, Insn::CondBranch {
                        val: is_modified,
                        if_true: BranchEdge { target: modified_block, args: vec![] },
                        if_false: BranchEdge { target: unmodified_block, args: vec![] }
                    });

                    // Push modified block: read Proc from EP.
                    let modified_val = fun.get_local_from_ep(modified_block, iseq, ep, ep_offset, level, types::BasicObject);
                    fun.push_insn(modified_block, Insn::Jump(BranchEdge { target: join_block, args: vec![modified_val] }));

                    // Push unmodified block: convert block handler to Proc.
                    let unmodified_val = fun.push_insn(unmodified_block, Insn::GetBlockParam {
                        ep_offset,
                        level,
                        state: exit_id,
                    });
                    fun.push_insn(unmodified_block, Insn::Jump(BranchEdge { target: join_block, args: vec![unmodified_val] }));

                    // Continue compilation from the join block at the next instruction.
                    if level == 0 {
                        state.setlocal(ep_offset, join_param);
                    }
                    state.stack_push(join_param);
                    block = join_block;
                }
                YARVINSN_pop => { state.stack_pop()?; }
                YARVINSN_dup => { state.stack_push(state.stack_top()?); }
                YARVINSN_dupn => {
                    // Duplicate the top N element of the stack. As we push, n-1 naturally
                    // points higher in the original stack.
                    let n = get_arg(pc, 0).as_usize();
                    for _ in 0..n {
                        state.stack_push(state.stack_topn(n-1)?);
                    }
                }
                YARVINSN_swap => {
                    let right = state.stack_pop()?;
                    let left = state.stack_pop()?;
                    state.stack_push(right);
                    state.stack_push(left);
                }
                YARVINSN_setn => {
                    let n = get_arg(pc, 0).as_usize();
                    let top = state.stack_top()?;
                    state.stack_setn(n, top);
                }
                YARVINSN_topn => {
                    let n = get_arg(pc, 0).as_usize();
                    let top = state.stack_topn(n)?;
                    state.stack_push(top);
                }
                YARVINSN_adjuststack => {
                    let mut n = get_arg(pc, 0).as_usize();
                    while n > 0 {
                        state.stack_pop()?;
                        n -= 1;
                    }
                }
                YARVINSN_opt_hash_freeze => {
                    let klass = HASH_REDEFINED_OP_FLAG;
                    let bop = BOP_FREEZE;
                    if !fun.guard_bop_not_redefined(block, klass, bop, exit_id) {
                        break;  // End the block
                    }
                    let recv = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    state.stack_push(recv);
                }
                YARVINSN_opt_ary_freeze => {
                    let klass = ARRAY_REDEFINED_OP_FLAG;
                    let bop = BOP_FREEZE;
                    if !fun.guard_bop_not_redefined(block, klass, bop, exit_id) {
                        break;  // End the block
                    }
                    let recv = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    state.stack_push(recv);
                }
                YARVINSN_opt_str_freeze => {
                    let klass = STRING_REDEFINED_OP_FLAG;
                    let bop = BOP_FREEZE;
                    if !fun.guard_bop_not_redefined(block, klass, bop, exit_id) {
                        break;  // End the block
                    }
                    let recv = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    state.stack_push(recv);
                }
                YARVINSN_opt_str_uminus => {
                    let klass = STRING_REDEFINED_OP_FLAG;
                    let bop = BOP_UMINUS;
                    if !fun.guard_bop_not_redefined(block, klass, bop, exit_id) {
                        break;  // End the block
                    }
                    let recv = fun.push_insn(block, Insn::Const { val: Const::Value(get_arg(pc, 0)) });
                    state.stack_push(recv);
                }
                YARVINSN_leave => {
                    let val = state.stack_pop()?;
                    match mode {
                        AddIseqMode::Standalone => {
                            fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                            fun.push_insn(block, Insn::Return { val })
                        },
                        AddIseqMode::Inlined { return_block, .. } => { fun.push_insn(block, Insn::Jump(BranchEdge { target: return_block, args: vec![val] })) }
                    };
                    break;  // Don't enqueue the next block as a successor
                }
                YARVINSN_throw => {
                    let throw_state = get_arg(pc, 0).as_u32();
                    let val = state.stack_pop()?;
                    // In a method frame with no covering ensure and no return TracePoint,
                    // `throw TAG_RETURN` returns from this frame like `leave`.
                    if throw_state == RUBY_TAG_RETURN
                        && unsafe { rb_get_iseq_body_type(iseq) } == ISEQ_TYPE_METHOD
                        && !unsafe { rb_zjit_iseq_ensure_covers_p(iseq, insn_idx) }
                        && !unsafe { rb_zjit_iseq_return_traced_p(iseq) } {
                        fun.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoTracePoint, state: exit_id });
                        match mode {
                            AddIseqMode::Standalone => {
                                fun.push_insn(block, Insn::CheckInterrupts { state: exit_id });
                                fun.push_insn(block, Insn::Return { val });
                            }
                            AddIseqMode::Inlined { return_block, .. } => {
                                fun.push_insn(block, Insn::Jump(BranchEdge { target: return_block, args: vec![val] }));
                            }
                        }
                        break;
                    }
                    // In an inlined block, turn a `throw` into a jump or a Return if the frames it
                    // unwinds are part of this function. See inlined_block_throw_targets.
                    if let AddIseqMode::Inlined { throw_targets: Some(targets), .. } = mode {
                        // `insn_idx` is already past the throw
                        let can_unwind = block_throw_unwinds(iseq, throw_state, insn_idx);
                        match (throw_state & VM_THROW_STATE_MASK, targets.break_target, targets.return_target) {
                            (RUBY_TAG_BREAK, Some(break_target), _) if can_unwind => {
                                // Pop the block frame and jump to the yielder's return block, which pops the
                                // yielder frame as its `leave` would, with the `break` value as its result.
                                incr_counter!(inline_throw_count);
                                fun.push_insn(block, targets.block_pop.insn()); // PopInlineFrame
                                fun.push_insn(block, Insn::Jump(BranchEdge { target: break_target, args: vec![val] }));
                                break;  // Don't enqueue the next block as a successor
                            }
                            (RUBY_TAG_RETURN, _, Some(return_target)) if can_unwind => {
                                // Pop the block frame and the yielder frame, then return from the block's local
                                // frame: an inlined one jumps to its return block with the value.
                                incr_counter!(inline_throw_count);
                                fun.push_insn(block, targets.block_pop.insn()); // PopInlineFrame
                                fun.push_insn(block, targets.yielder_pop.insn()); // PopInlineFrame
                                match return_target {
                                    InlinedReturnTarget::Return => fun.push_insn(block, Insn::Return { val }),
                                    InlinedReturnTarget::Jump(target) => fun.push_insn(block, Insn::Jump(BranchEdge { target, args: vec![val] })),
                                };
                                break;  // Don't enqueue the next block as a successor
                            }
                            _ => {}
                        }
                    }
                    fun.push_insn(block, Insn::Throw { throw_state, val, state: exit_id });
                    break;  // Don't enqueue the next block as a successor
                }

                // These are opt_send_without_block and all the opt_* instructions
                // specialized to a certain method that could also be serviced
                // using the general send implementation. The optimizer start from
                // a general send for all of these later in the pipeline.
                YARVINSN_opt_nil_p |
                YARVINSN_opt_plus |
                YARVINSN_opt_minus |
                YARVINSN_opt_mult |
                YARVINSN_opt_div |
                YARVINSN_opt_mod |
                YARVINSN_opt_eq |
                YARVINSN_opt_neq |
                YARVINSN_opt_lt |
                YARVINSN_opt_le |
                YARVINSN_opt_gt |
                YARVINSN_opt_ge |
                YARVINSN_opt_ltlt |
                YARVINSN_opt_aset |
                YARVINSN_opt_length |
                YARVINSN_opt_size |
                YARVINSN_opt_aref |
                YARVINSN_opt_empty_p |
                YARVINSN_opt_succ |
                YARVINSN_opt_and |
                YARVINSN_opt_or |
                YARVINSN_opt_not |
                YARVINSN_opt_regexpmatch2 |
                YARVINSN_opt_send_without_block => {
                    // NB: opt_neq has two cd; get_arg(0) is for eq and get_arg(1) is for neq
                    let cd_idx = if opcode == YARVINSN_opt_neq { 1 } else { 0 };
                    let cd: *const rb_call_data = get_arg(pc, cd_idx).as_ptr();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle tailcall; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    let argc = crate::profile::num_arguments_on_stack(cd);
                    let mid = unsafe { rb_vm_ci_mid(call_info) };

                    // Check for calls to directives
                    if argc == 0
                        && (mid == ID!(induce_side_exit_bang) || mid == ID!(induce_compile_failure_bang) || mid == ID!(induce_breakpoint_bang))
                        && fun.type_of(state.stack_top()?)
                              .ruby_object()
                              .is_some_and(|obj| obj == VALUE(state::ZJIT_MODULE.load(Ordering::Relaxed)))
                    {

                        if mid == ID!(induce_side_exit_bang)
                            && state::zjit_module_method_match_serial(ID!(induce_side_exit_bang), &state::INDUCE_SIDE_EXIT_SERIAL)
                        {
                            fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::DirectiveInduced), recompile: None });
                            break;  // End the block
                        }
                        if mid == ID!(induce_compile_failure_bang)
                            && state::zjit_module_method_match_serial(ID!(induce_compile_failure_bang), &state::INDUCE_COMPILE_FAILURE_SERIAL)
                        {
                            return Err(ParseError::DirectiveInduced);
                        }
                        if mid == ID!(induce_breakpoint_bang)
                            && state::zjit_module_method_match_serial(ID!(induce_breakpoint_bang), &state::INDUCE_BREAKPOINT_SERIAL)
                        {
                            fun.push_insn(block, Insn::BreakPoint);
                            state.stack_pop()?; // pop the receiver (::RubyVM::ZJIT)
                            state.stack_push(fun.push_insn(block, Insn::Const { val: Const::Value(Qnil) }));
                        }
                    }

                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }

                    let args = state.stack_pop_n(argc)?;
                    let recv = state.stack_pop()?;
                    let lengths = fun.caller_splat_lengths(call_info, recv, exit_id, &profiles);
                    let caller_splat_length = if lengths.len() == 1 { Some(lengths[0]) } else { None };

                    if let Some(summary) = fun.polymorphic_summary(&profiles, recv, exit_id) {
                        let join_block = fun.new_block(insn_idx);
                        let join_param = fun.push_insn(join_block, Insn::Param);
                        let fallback_block = fun.new_block(insn_idx);
                        let arms = polymorphic_arms(&summary);
                        for (index, (expected, buckets)) in arms.iter().enumerate() {
                            let expected = *expected;
                            let iftrue_block = fun.new_block(insn_idx);
                            // The final receiver miss joins length misses at the shared fallback.
                            let fall_through = if index + 1 == arms.len() { fallback_block } else { fun.new_block(insn_idx) };
                            fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                                val: recv,
                                expected,
                                if_true: BranchEdge { target: iftrue_block, args: vec![] },
                                if_false: BranchEdge { target: fall_through, args: vec![] }
                            })));
                            block = fall_through;
                            // Take a fresh Snapshot rather than
                            // reusing exit_id so type specialization resolves the receiver from
                            // its refined, exact type instead of the polymorphic profile that is
                            // keyed at exit_id.
                            let snapshot = fun.push_insn(iftrue_block, Insn::Snapshot { state: Box::new(exit_state.clone()) });
                            // Keep the other operands' profile entries visible at the fresh
                            // Snapshot so the specialized send can still see argument profiles
                            // (e.g. Array#[] needs a Fixnum-profiled index to be inlined). The
                            // receiver's polymorphic entry is dropped and replaced by an entry
                            // for only the profiled types this arm stands for, so
                            // type_specialize sees their shapes (e.g. for attr_reader).
                            profiles.copy_entries_except(exit_id, snapshot, recv, fun);
                            profiles.add_entry(snapshot, recv, polymorphic_arm_summary(buckets));
                            let refined_recv = fun.push_insn(iftrue_block, Insn::RefineType { val: recv, new_type: expected });
                            // Set the refined type now; otherwise length selection sees Any and cannot
                            // identify the ISEQ callee needed for polymorphic splat dispatch.
                            fun.insn_types[refined_recv] = expected;
                            let lengths = fun.caller_splat_lengths(call_info, refined_recv, snapshot, &profiles);
                            let send = Insn::Send { recv: refined_recv, cd, block: None, args: args.clone(), caller_splat_length, state: snapshot, reason: Uncategorized(opcode.into()) };
                            if lengths.len() > 1 {
                                // Receiver and length misses share the original, unexpanded Send.
                                fun.dispatch_caller_splat(iftrue_block, send, &lengths, fallback_block, join_block);
                            } else {
                                let send = fun.push_insn(iftrue_block, send);
                                fun.push_insn(iftrue_block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                            }
                        }
                        // In the fallthrough case, do a generic interpreter send and then join.
                        let reason = SendPolymorphicFallback;
                        let send = fun.push_insn(block, Insn::Send { recv, cd, block: None, args, caller_splat_length, state: exit_id, reason });
                        fun.push_insn(block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                        state.stack_push(join_param);
                        // Continue compilation from the join block at the next instruction.
                        block = join_block;
                    } else if lengths.len() > 1 {
                        // Without polymorphic receiver dispatch, branch only on the profiled splat lengths.
                        let join_block = fun.new_block(insn_idx);
                        let join_param = fun.push_insn(join_block, Insn::Param);
                        let fallback_block = fun.new_block(insn_idx);
                        let send = Insn::Send { recv, cd, block: None, args, caller_splat_length: None, state: exit_id, reason: Uncategorized(opcode.into()) };
                        fun.dispatch_caller_splat(block, send.clone(), &lengths, fallback_block, join_block);
                        let send = fun.push_insn(fallback_block, send);
                        fun.push_insn(fallback_block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                        state.stack_push(join_param);
                        block = join_block;
                    } else {
                        // Maybe monomorphic; handled in type_specialize
                        let send = fun.push_insn(block, Insn::Send { recv, cd, block: None, args, caller_splat_length, state: exit_id, reason: Uncategorized(opcode.into()) });
                        state.stack_push(send);
                    }
                }
                YARVINSN_send => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let blockiseq: IseqPtr = get_arg(pc, 1).as_iseq();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle tailcall; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }
                    let block_arg = (flags & VM_CALL_ARGS_BLOCKARG) != 0;

                    let args = state.stack_pop_n(crate::profile::num_arguments_on_stack(cd))?;
                    let recv = state.stack_pop()?;
                    let block_handler = if !blockiseq.is_null() {
                        Some(BlockHandler::BlockIseq(blockiseq))
                    } else if block_arg {
                        Some(BlockHandler::BlockArg)
                    } else {
                        None
                    };
                    let lengths = fun.caller_splat_lengths(call_info, recv, exit_id, &profiles);
                    let caller_splat_length = if lengths.len() == 1 { Some(lengths[0]) } else { None };
                    // Spill once for all arms in the polymorphic dispatch tree
                    let send_state = spill_locals_for_block(fun, &mut profiles, block, blockiseq, &exit_state, exit_id, ep_escaped);
                    if let Some(summary) = fun.polymorphic_summary(&profiles, recv, exit_id) {
                        let join_block = fun.new_block(insn_idx);
                        let join_param = fun.push_insn(join_block, Insn::Param);
                        for (expected, buckets) in polymorphic_arms(&summary) {
                            let iftrue_block = fun.new_block(insn_idx);
                            let fall_through = fun.new_block(insn_idx);
                            fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                                val: recv,
                                expected,
                                if_true: BranchEdge { target: iftrue_block, args: vec![] },
                                if_false: BranchEdge { target: fall_through, args: vec![] }
                            })));
                            block = fall_through;
                            // Take a fresh Snapshot rather than
                            // reusing exit_id so type specialization resolves the receiver from
                            // its refined, exact type instead of the polymorphic profile that is
                            // keyed at exit_id.
                            let snapshot = fun.push_insn(iftrue_block, Insn::Snapshot { state: Box::new(fun.frame_state(send_state)) });
                            // Keep the other operands' profile entries visible at the fresh
                            // Snapshot so the specialized send can still see argument profiles
                            // (e.g. Array#[] needs a Fixnum-profiled index to be inlined). The
                            // receiver's polymorphic entry is dropped and replaced by an entry
                            // for only the profiled types this arm stands for, so
                            // type_specialize sees their shapes (e.g. for attr_reader).
                            profiles.copy_entries_except(exit_id, snapshot, recv, fun);
                            profiles.add_entry(snapshot, recv, polymorphic_arm_summary(&buckets));
                            let refined_recv = fun.push_insn(iftrue_block, Insn::RefineType { val: recv, new_type: expected });
                            let send = fun.push_insn(iftrue_block, Insn::Send { recv: refined_recv, cd, block: block_handler, args: args.clone(), caller_splat_length, state: snapshot, reason: Uncategorized(opcode.into()) });
                            fun.push_insn(iftrue_block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                        }
                        // In the fallthrough case, do a generic interpreter send and then join.
                        let reason = SendPolymorphicFallback;
                        let send = fun.push_insn(block, Insn::Send { recv, cd, block: block_handler, args, caller_splat_length, state: send_state, reason });
                        fun.push_insn(block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                        state.stack_push(join_param);
                        // Continue compilation from the join block at the next instruction.
                        block = join_block;
                    } else {
                        // Maybe monomorphic; handled in type_specialize
                        let send = fun.push_insn(block, Insn::Send { recv, cd, block: block_handler, args, caller_splat_length, state: send_state, reason: Uncategorized(opcode.into()) });
                        state.stack_push(send);
                    }

                    if let Some(BlockHandler::BlockIseq(blockiseq)) = block_handler {
                        // Reload locals that may have been modified by the blockiseq.
                        fun.reload_locals_modified_by_block(block, iseq, blockiseq, &mut state, ep_escaped);
                    }
                }
                YARVINSN_sendforward => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let blockiseq: IseqPtr = get_arg(pc, 1).as_iseq();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    let forwarding = (flags & VM_CALL_FORWARDING) != 0;
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle the call type; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }
                    let argc = unsafe { vm_ci_argc((*cd).ci) };

                    let args = state.stack_pop_n(argc as usize + usize::from(forwarding))?;
                    let recv = state.stack_pop()?;
                    // Put locals accessed by the block into frame memory before the call.
                    let send_state = spill_locals_for_block(fun, &mut profiles, block, blockiseq, &exit_state, exit_id, ep_escaped);
                    let send_forward = fun.push_insn(block, Insn::SendForward { recv, cd, blockiseq, args, state: send_state, reason: SendForwardNotSpecialized });
                    state.stack_push(send_forward);

                    if !blockiseq.is_null() {
                        // Reload locals that may have been modified by the blockiseq.
                        fun.reload_locals_modified_by_block(block, iseq, blockiseq, &mut state, ep_escaped);
                    }
                }
                YARVINSN_invokesuper => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle tailcall; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }
                    let args = state.stack_pop_n(crate::profile::num_arguments_on_stack(cd))?;
                    let recv = state.stack_pop()?;
                    let blockiseq: IseqPtr = get_arg(pc, 1).as_ptr();
                    // Put locals accessed by the block into frame memory before the call.
                    let send_state = spill_locals_for_block(fun, &mut profiles, block, blockiseq, &exit_state, exit_id, ep_escaped);
                    let result = fun.push_insn(block, Insn::InvokeSuper { recv, cd, blockiseq, args, state: send_state, reason: Uncategorized(opcode.into()) });
                    state.stack_push(result);

                    if !blockiseq.is_null() {
                        // Reload locals that may have been modified by the blockiseq.
                        fun.reload_locals_modified_by_block(block, iseq, blockiseq, &mut state, ep_escaped);
                    }
                }
                YARVINSN_invokesuperforward => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let blockiseq: IseqPtr = get_arg(pc, 1).as_iseq();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    let forwarding = (flags & VM_CALL_FORWARDING) != 0;
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle tailcall; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }
                    let argc = unsafe { vm_ci_argc((*cd).ci) };
                    let args = state.stack_pop_n(argc as usize + usize::from(forwarding))?;
                    let recv = state.stack_pop()?;
                    // Put locals accessed by the block into frame memory before the call.
                    let send_state = spill_locals_for_block(fun, &mut profiles, block, blockiseq, &exit_state, exit_id, ep_escaped);
                    let result = fun.push_insn(block, Insn::InvokeSuperForward { recv, cd, blockiseq, args, state: send_state, reason: InvokeSuperForwardNotSpecialized });
                    state.stack_push(result);

                    if !blockiseq.is_null() {
                        // Reload locals that may have been modified by the blockiseq.
                        fun.reload_locals_modified_by_block(block, iseq, blockiseq, &mut state, ep_escaped);
                    }
                }
                YARVINSN_invokeblock => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let call_info = unsafe { (*cd).ci };
                    let flags = unsafe { rb_vm_ci_flag(call_info) };
                    if let Err(call_type) = unhandled_call_type(flags) {
                        // Can't handle tailcall; side-exit into the interpreter
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledCallType(call_type)), recompile: None });
                        break;  // End the block
                    }
                    // Side-exit send fallbacks while tracing to avoid FLAG_FINISH breaking throw TAG_RETURN semantics
                    if unsafe { rb_zjit_iseq_tracing_currently_enabled() } {
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::SendWhileTracing), recompile: None });
                        break;
                    }
                    let args = state.stack_pop_n(crate::profile::num_arguments_on_stack(cd))?;

                    // The profiled block handler distribution. All the specializations below
                    // (IFUNC, inline-ISEQ, and polymorphic ISEQ dispatch) key off this summary.
                    let block_handler_summary = payload.profile.get_operand_types(exit_state.insn_idx).and_then(|types| {
                        if let [block_handler_distribution] = types {
                            Some(TypeDistributionSummary::new(block_handler_distribution))
                        } else {
                            None
                        }
                    });

                    // The profile is per callee ISEQ and may describe other callers' blocks.
                    // For a known &proc its IFUNC/ISEQ guards would always fail.
                    let inlined_blockarg_proc = matches!(mode, AddIseqMode::Inlined { block: Some(BlockHandler::BlockArgProc(_)), .. });

                    // Collect the profiled ISEQ blocks that can be invoked directly with a JIT-to-JIT call.
                    let mut fallback_reason = InvokeBlockNotSpecialized;
                    // The first entry of buckets is the most common type, so it will be inserted to direct_iseqs first too.
                    let mut direct_iseqs: Vec<IseqPtr> = vec![];
                    if let Some(summary) = block_handler_summary.as_ref().filter(|_| !inlined_blockarg_proc) {
                        if can_direct_invoke_block(flags)
                            && (summary.is_monomorphic() || summary.is_polymorphic() || summary.is_skewed_polymorphic()) {
                            for &profiled_type in summary.buckets() {
                                let obj = profiled_type.class();
                                if unsafe { rb_IMEMO_TYPE_P(obj, imemo_iseq) == 1 } {
                                    let iseq = obj.as_iseq();
                                    match can_direct_invoke_block_iseq(iseq, args.len(), false) {
                                        // Push an ISEQ that can be dispatched directly, deduplicating direct_iseqs.
                                        Ok(()) => if !direct_iseqs.contains(&iseq) {
                                            direct_iseqs.push(iseq);
                                        }
                                        Err(reason) => fallback_reason = reason,
                                    }
                                }
                            }
                        }
                    }

                    let inlined_known_block = if let AddIseqMode::Inlined { block: Some(BlockHandler::BlockIseq(bi)), .. } = mode {
                        if can_direct_invoke_block(flags)
                            // `blockiseq` is only set for inlined methods, so exit_state.iseq is a method iseq and this is
                            // always 0. That matters because the emit below is guard-free and bakes in both level 0
                            // and *this* frame's block (bi) — sound only when the yield resolves to this exact frame.
                            // Inlined blocks don't set `blockiseq` since their yield resolves to an ancestor frame (level > 0).
                            // TODO: To stay guard-free there, we'd bake in get_lvar_level(...) as the level and fetch
                            // that ancestor's blockiseq from the inline caller chain instead of bi.
                            && get_lvar_level(exit_state.iseq) == 0 {
                            // Allow a literal block that may `throw`. Its `break` and non-local `return` unwind the
                            // frames like the interpreter, and the iterations that don't throw skip the generic dispatch.
                            match can_direct_invoke_block_iseq(bi, args.len(), true) {
                                Ok(()) => Some(bi),
                                Err(reason) => {
                                    fallback_reason = reason;
                                    None
                                }
                            }
                        } else { None }
                    } else { None };

                    let result = if let Some(block_iseq) = inlined_known_block {
                        fun.push_invoke_block_iseq_direct(block, iseq, block_iseq, 0, args, exit_id)
                    } else if inlined_blockarg_proc {
                        // TODO: Specialize a known BlockArgProc. InvokeBlockIseqDirect assumes a non-lambda
                        // ISEQ block, so it needs guards on what the Proc wraps.
                        fun.push_insn(block, Insn::InvokeBlock { cd, args, state: exit_id, reason: fallback_reason })
                    } else {
                        let level = get_lvar_level(exit_state.iseq);
                        let (continue_block, result) = if !direct_iseqs.is_empty() {
                            let monomorphic_iseq = block_handler_summary.as_ref().is_some_and(|summary| summary.is_monomorphic());
                            fun.dispatch_invoke_block_iseqs(&direct_iseqs, monomorphic_iseq, block, insn_idx, level, cd, flags, args, exit_id)
                        } else {
                            fun.dispatch_invoke_block_fallback(block, insn_idx, level, None, cd, flags, args, exit_id, fallback_reason)
                        };
                        // Continue compilation from the block the dispatch ended in
                        block = continue_block;
                        result
                    };
                    state.stack_push(result);
                }
                YARVINSN_getglobal => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let result = fun.push_insn(block, Insn::GetGlobal { id, state: exit_id });
                    state.stack_push(result);
                }
                YARVINSN_setglobal => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let val = state.stack_pop()?;
                    fun.push_insn(block, Insn::SetGlobal { id, val, state: exit_id });
                }
                YARVINSN_getinstancevariable => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let ic = get_arg(pc, 1).as_ptr();
                    // ic is in arg 1
                    let summary = fun.profile_summary(&profiles, self_param, exit_id);
                    let self_param = fun.guard_heap(block, self_param, exit_id);
                    // Filter out profiled types we don't care to optimize
                    let profiled_types = summary.buckets().iter().filter(|profiled_type| {
                        // Instance variable lookups on immediate values are always nil; don't bother
                        !profiled_type.flags().is_immediate()
                        // Too-complex shapes use hash tables for ivars;
                        // rb_shape_get_iv_index doesn't work for them.
                        // Let the fallthrough GetIvar handle these.
                        && !profiled_type.shape().is_complex()
                    }).collect::<Vec<_>>();
                    // We might have two objects of class A and B with the same shape; de-duplicate
                    // profiled types by shape. This is just an optimization to reduce code size.
                    let mut profiled_types_unique_shapes = Vec::with_capacity(profiled_types.len());
                    for &profiled_type in profiled_types {
                        if profiled_types_unique_shapes.iter().any(|t: &ProfiledType| t.shape() == profiled_type.shape()) {
                            continue;
                        }
                        profiled_types_unique_shapes.push(profiled_type);
                    }
                    let Some((new_block, result)) = fun.dispatch_getivar(
                        &profiled_types_unique_shapes,
                        block,
                        insn_idx,
                        self_param,
                        id,
                        ic,
                        exit_id,
                    ) else {
                        // Side-exiting unconditionally; end the block
                        break;
                    };
                    block = new_block;
                    state.stack_push(result);
                }
                YARVINSN_setinstancevariable => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let ic: *const iseq_inline_iv_cache_entry = get_arg(pc, 1).as_ptr();
                    let val = state.stack_pop()?;
                    let unrefined_self_param = self_param;
                    let summary = fun.profile_summary(&profiles, self_param, exit_id);
                    // Filter out profiled types we don't know how to optimize and de-duplicate shapes.
                    let mut seen_shapes = Vec::with_capacity(summary.buckets().len());
                    let mut specs = Vec::with_capacity(summary.buckets().len());
                    let mut unoptimized_reason = None;
                    for &profiled_type in summary.buckets() {
                        let shape = if profiled_type.flags().is_immediate() {
                            INVALID_SHAPE_ID
                        } else {
                            profiled_type.shape()
                        };
                        if seen_shapes.contains(&shape) {
                            continue;
                        }
                        seen_shapes.push(shape);
                        match fun.prepare_optimized_setivar(id, profiled_type) {
                            Ok(spec) => specs.push(spec),
                            Err(counter) => {
                                unoptimized_reason.get_or_insert(counter);
                            },
                        }
                    }
                    if !specs.is_empty() || unoptimized_reason.is_none() {
                        self_param = fun.guard_heap(block, self_param, exit_id);
                    }
                    let Some(new_block) = fun.dispatch_setivar(
                        &specs,
                        unoptimized_reason,
                        block,
                        insn_idx,
                        self_param,
                        id,
                        ic,
                        val,
                        exit_id,
                    ) else {
                        // Side-exiting unconditionally; end the block.
                        break;
                    };
                    block = new_block;
                    // SetIvar will raise if self is an immediate. If it raises, we will have
                    // exited JIT code. So upgrade the type within JIT code to a heap object.
                    self_param = fun.push_insn(block, Insn::RefineType { val: unrefined_self_param, new_type: types::HeapBasicObject });
                }
                YARVINSN_getclassvariable => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let ic = get_arg(pc, 1).as_ptr();
                    let result = fun.push_insn(block, Insn::GetClassVar { id, ic, state: exit_id });
                    state.stack_push(result);
                }
                YARVINSN_setclassvariable => {
                    let id = ID(get_arg(pc, 0).as_u64());
                    let ic = get_arg(pc, 1).as_ptr();
                    let val = state.stack_pop()?;
                    fun.push_insn(block, Insn::SetClassVar { id, val, ic, state: exit_id });
                }
                YARVINSN_opt_reverse => {
                    // Reverse the order of the top N stack items.
                    let n = get_arg(pc, 0).as_usize();
                    for i in 0..n/2 {
                        let bottom = state.stack_topn(n - 1 - i)?;
                        let top = state.stack_topn(i)?;
                        state.stack_setn(i, bottom);
                        state.stack_setn(n - 1 - i, top);
                    }
                }
                YARVINSN_newrange => {
                    let flag = RangeType::from(get_arg(pc, 0).as_u32());
                    let high = state.stack_pop()?;
                    let low = state.stack_pop()?;
                    let insn_id = fun.push_insn(block, Insn::NewRange { low, high, flag, state: exit_id });
                    state.stack_push(insn_id);
                }
                YARVINSN_invokebuiltin => {
                    let bf: *const rb_builtin_function = get_arg(pc, 0).as_ptr();
                    let mut args = vec![];
                    for _ in 0..unsafe { (*bf).argc } {
                        args.push(state.stack_pop()?);
                    }
                    args.push(self_param);
                    args.reverse();

                    // Check if this builtin is annotated
                    let return_type = ZJITState::get_method_annotations()
                        .get_builtin_return_type(bf);

                    let builtin_attrs = unsafe { rb_jit_iseq_builtin_attrs(iseq) };
                    let leaf = builtin_attrs & BUILTIN_ATTR_LEAF != 0;

                    let insn_id = fun.try_inline_invoke_builtin(block, Insn::InvokeBuiltin {
                        bf,
                        recv: self_param,
                        args,
                        state: exit_id,
                        leaf,
                        return_type,
                    });
                    state.stack_push(insn_id);
                }
                YARVINSN_opt_invokebuiltin_delegate |
                YARVINSN_opt_invokebuiltin_delegate_leave => {
                    let bf: *const rb_builtin_function = get_arg(pc, 0).as_ptr();
                    let argc = unsafe { (*bf).argc } as usize;
                    let index = get_arg(pc, 1).as_usize();

                    let mut args = vec![self_param];
                    for &local in state.locals().skip(index).take(argc) {
                        args.push(local);
                    }

                    // Check if this builtin is annotated
                    let return_type = ZJITState::get_method_annotations()
                        .get_builtin_return_type(bf);

                    let builtin_attrs = unsafe { rb_jit_iseq_builtin_attrs(iseq) };
                    let leaf = builtin_attrs & BUILTIN_ATTR_LEAF != 0;

                    let insn_id = fun.try_inline_invoke_builtin(block, Insn::InvokeBuiltin {
                        bf,
                        recv: self_param,
                        args,
                        state: exit_id,
                        leaf,
                        return_type,
                    });
                    state.stack_push(insn_id);
                }
                YARVINSN_objtostring => {
                    let cd: *const rb_call_data = get_arg(pc, 0).as_ptr();
                    let argc = crate::profile::num_arguments_on_stack(cd);
                    assert_eq!(0, argc, "objtostring should not have args");
                    let recv = state.stack_pop()?;
                    // TODO(max): Handle polymorphic profiles
                    let result = if let Some(profiled_type) = fun.monomorphic_summary(&profiles, recv, exit_id) {
                        if profiled_type.is_string() {
                            // TODO(max): Do we need PatchPoint? We are checking T_STRING-ness.
                            fun.push_insn(block, Insn::PatchPoint { invariant: Invariant::NoSingletonClass { klass: profiled_type.class() }, state: exit_id });
                            fun.guard_type_recompile(block, recv, types::String, exit_id, Recompile)
                        } else if let Some(str) = fun.try_objtostring_cfunc(block, recv, profiled_type, cd, exit_id) {
                            str
                        } else {
                            let recv = fun.push_insn(block, Insn::GuardType { val: recv, guard_type: Type::from_profiled_type(profiled_type), state: exit_id, recompile: None });
                            fun.push_insn(block, Insn::Send { recv, cd, block: None, args: vec![], caller_splat_length: None, state: exit_id, reason: ObjToStringNotString })
                        }
                    } else {
                        let iftrue_block = fun.new_block(insn_idx);
                        let mut iffalse_block = fun.new_block(insn_idx);
                        let join_block = fun.new_block(insn_idx);
                        fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                            val: recv,
                            expected: types::String,
                            if_true: BranchEdge { target: iftrue_block, args: vec![] },
                            if_false: BranchEdge { target: iffalse_block, args: vec![] }
                        })));
                        // true block
                        let refined = fun.push_insn(iftrue_block, Insn::RefineType { val: recv, new_type: types::String });
                        fun.push_insn(iftrue_block, Insn::Jump(BranchEdge { target: join_block, args: vec![refined] }));
                        if let Some(summary) = fun.polymorphic_summary(&profiles, recv, exit_id) {
                            for (expected, buckets) in polymorphic_arms(&summary) {
                                if buckets[0].is_string() {
                                    continue;
                                }
                                let arm_block = fun.new_block(insn_idx);
                                let refined = fun.push_insn(arm_block, Insn::RefineType { val: recv, new_type: expected });
                                if let Some(str) = fun.try_objtostring_cfunc(arm_block, refined, buckets[0], cd, exit_id) {
                                    let next_block = fun.new_block(insn_idx);
                                    fun.push_insn(iffalse_block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                                        val: recv,
                                        expected,
                                        if_true: BranchEdge { target: arm_block, args: vec![] },
                                        if_false: BranchEdge { target: next_block, args: vec![] }
                                    })));
                                    fun.push_insn(arm_block, Insn::Jump(BranchEdge { target: join_block, args: vec![str] }));
                                    iffalse_block = next_block;
                                }
                            }
                        }
                        // false block
                        let refined = fun.push_insn(iffalse_block, Insn::RefineType { val: recv, new_type: types::NotString });
                        let send = fun.push_insn(iffalse_block, Insn::Send { recv: refined, cd, block: None, args: vec![], caller_splat_length: None, state: exit_id, reason: ObjToStringNotString });
                        fun.push_insn(iffalse_block, Insn::Jump(BranchEdge { target: join_block, args: vec![send] }));
                        // join block
                        block = join_block;
                        fun.push_insn(join_block, Insn::Param)
                    };
                    state.stack_push(result);
                }
                YARVINSN_anytostring => {
                    let str = state.stack_pop()?;
                    let val = state.stack_pop()?;

                    // Mirror logic of rb_obj_as_string_result() (`anytostring` in insns.def)
                    let iftrue_block = fun.new_block(insn_idx);
                    let iffalse_block = fun.new_block(insn_idx);
                    let join_block = fun.new_block(insn_idx);
                    fun.push_insn(block, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
                        val: str,
                        expected: types::String,
                        if_true: BranchEdge { target: iftrue_block, args: vec![] },
                        if_false: BranchEdge { target: iffalse_block, args: vec![] }
                    })));
                    // true block
                    let refined = fun.push_insn(iftrue_block, Insn::RefineType { val: str, new_type: types::String });
                    fun.push_insn(iftrue_block, Insn::Jump(BranchEdge { target: join_block, args: vec![refined] }));
                    // false block
                    let anytostring = fun.push_insn(iffalse_block, Insn::AnyToString { val, state: exit_id });
                    fun.push_insn(iffalse_block, Insn::Jump(BranchEdge { target: join_block, args: vec![anytostring] }));
                    // join block
                    block = join_block;
                    let result = fun.push_insn(join_block, Insn::Param);
                    state.stack_push(result);
                }
                YARVINSN_getspecial => {
                    let key = get_arg(pc, 0).as_u64();
                    let svar = get_arg(pc, 1).as_u64();

                    if svar == 0 {
                        // TODO: Handle non-backref
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnknownSpecialVariable(key)), recompile: None });
                        // End the block
                        break;
                    } else if svar & 0x01 != 0 {
                        // Handle symbol backrefs like $&, $`, $', $+
                        let shifted_svar: u8 = (svar >> 1).try_into().unwrap();
                        let symbol_type = SpecialBackrefSymbol::try_from(shifted_svar).expect("invalid backref symbol");
                        let result = fun.push_insn(block, Insn::GetSpecialSymbol { symbol_type, state: exit_id });
                        state.stack_push(result);
                    } else {
                        // Handle number backrefs like $1, $2, $3
                        let result = fun.push_insn(block, Insn::GetSpecialNumber { nth: svar, state: exit_id });
                        state.stack_push(result);
                    }
                }
                YARVINSN_expandarray => {
                    let num = get_arg(pc, 0).as_u64();
                    let flag = get_arg(pc, 1).as_u64();
                    if flag != 0 && flag != 1 {
                        // Post arguments (0x02 and 0x03) are not supported.
                        fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledYARVInsn(opcode)), recompile: None });
                        break;  // End the block
                    }
                    let val = state.stack_pop()?;
                    let is_splat = flag & 0x01 != 0;
                    // `a, b = nil` is common in Ragel-generated parsers, and the ArrayExact guard
                    // below would always side-exit there, so specialize on a profiled nil.
                    let profiled_nil = payload.profile.get_operand_types(exit_state.insn_idx).is_some_and(|types| {
                        if let [distribution] = types {
                            let summary = TypeDistributionSummary::new(distribution);
                            summary.is_monomorphic() && summary.bucket(0).is_nil()
                        } else {
                            false
                        }
                    });
                    if profiled_nil && fun.assume_method_not_defined(block, unsafe { rb_cNilClass }, ID!(to_ary), exit_id) {
                        // vm_expandarray treats a non-Array that rb_check_array_type() can't convert
                        // as the one-element array [val].
                        let val = fun.push_insn(block, Insn::GuardType { val, guard_type: types::NilClass, state: exit_id, recompile: Some(Recompile) });
                        if is_splat {
                            let elements = if num == 0 { vec![val] } else { vec![] };
                            let rest = fun.push_insn(block, Insn::NewArray { elements, state: exit_id });
                            state.stack_push(rest);
                        }
                        for _ in 0..num {
                            state.stack_push(val);
                        }
                    } else {
                        let array = fun.push_insn(block, Insn::GuardType { val, guard_type: types::ArrayExact, state: exit_id, recompile: None });
                        let length = fun.push_insn(block, Insn::ArrayLength { array });
                        // Build the rest Array as in vm_expandarray's normal-path is_splat branch:
                        // rb_ary_new() when num > len, otherwise rb_ary_new4(len - num, ptr + num).
                        if is_splat {
                            let rest = fun.push_insn(block, Insn::NewArray { elements: vec![], state: exit_id });
                            let start = fun.push_insn(block, Insn::Const { val: Const::CInt64(num.try_into().unwrap()) });
                            let one = fun.push_insn(block, Insn::Const { val: Const::CInt64(1) });
                            let loop_block = fun.new_block(insn_idx);
                            let body_block = fun.new_block(insn_idx);
                            let join_block = fun.new_block(insn_idx);
                            fun.push_insn(block, Insn::Jump(BranchEdge { target: loop_block, args: vec![start] }));

                            let index = fun.push_insn(loop_block, Insn::Param);
                            let in_bounds = fun.push_insn(loop_block, Insn::IntLt { left: index, right: length });
                            // Continue copying into the rest Array while source elements remain.
                            fun.push_insn(loop_block, Insn::CondBranch {
                                val: in_bounds,
                                if_true: BranchEdge { target: body_block, args: vec![] },
                                if_false: BranchEdge { target: join_block, args: vec![] },
                            });

                            let element = fun.push_insn(body_block, Insn::ArrayAref { array, index });
                            fun.push_insn(body_block, Insn::ArrayPush { array: rest, val: element, state: exit_id });
                            // index < array length <= ARY_MAX_SIZE < i64::MAX, so this cannot overflow.
                            let next_index = fun.push_insn(body_block, Insn::IntAdd { left: index, right: one });
                            fun.push_insn(body_block, Insn::Jump(BranchEdge { target: loop_block, args: vec![next_index] }));

                            block = join_block;
                            state.stack_push(rest);
                        }
                        for i in (0..num).rev() {
                            let index = fun.push_insn(block, Insn::Const { val: Const::CInt64(i.try_into().unwrap()) });
                            let element = fun.push_insn(block, Insn::ArrayArefChecked { array, index, length });
                            state.stack_push(element);
                        }
                    }
                }
                _ => {
                    // Unhandled opcode; side-exit into the interpreter
                    fun.push_insn(block, Insn::SideExit { state: exit_id, reason: Box::new(SideExitReason::UnhandledYARVInsn(opcode)), recompile: None });
                    break;  // End the block
                }
            }

            // Patch point right after the call rather than lazily at the next local access:
            // a lazy flag needs dataflow to be correct at merge points and can emit duplicates.
            if !ep_escaped && !state.locals.is_empty() && insn_idx < iseq_size
                && invalidates_locals(opcode, unsafe { pc.offset(1) }) {
                fun.gen_post_send_no_ep_escape_patch_point(block, &state, insn_idx);
            }

            if insn_idx_to_block.contains_key(&insn_idx) {
                let target = insn_idx_to_block[&insn_idx];
                fun.push_insn(block, Insn::Jump(BranchEdge { target, args: state.as_args(self_param) }));
                queue.push_back((state.locals.len(), state.stack_size(), target, insn_idx));
                break;  // End the block
            }
        }
    }

    if matches!(mode, AddIseqMode::Standalone) {
        // Populate the entries superblock with an Entries instruction targeting all entry blocks
        fun.seal_entries();

        fun.set_param_types();
        fun.infer_types();

        match get_option!(dump_hir_init) {
            Some(DumpHIR::WithoutSnapshot) => print_hir_dump("Initial HIR", &FunctionPrinter::without_snapshot(fun)),
            Some(DumpHIR::All) => print_hir_dump("Initial HIR", &FunctionPrinter::with_snapshot(fun)),
            Some(DumpHIR::Debug) => print_hir_dump("Initial HIR", &format_args!("{:#?}", fun)),
            None => {},
        }
    }
    if matches!(mode, AddIseqMode::Inlined { .. }) {
        // Materialized inlined frames also need fresh interpreter profiles.
        reset_profiles_remaining(iseq);
    }

    Ok(AddIseqResult { body_entry_block, profiles })
}

/// Compile an entry_block for the interpreter
fn compile_entry_block(fun: &mut Function, jit_entry_insns: &[u32], insn_idx_to_block: &HashMap<u32, BlockId>) {
    let mut entry_block = fun.entry_block;
    let (self_param, entry_state) = compile_entry_state(fun);
    let mut pc: Option<InsnId> = None;
    let &all_opts_passed_insn_idx = jit_entry_insns.last().unwrap();

    if get_option!(stats) {
        fun.count_iseq_calls(entry_block);
    }

    // Check-and-jump for each missing optional PC
    let mut iter = jit_entry_insns.iter().peekable();
    while let Some(&jit_entry_insn) = iter.next() {
        if jit_entry_insn == all_opts_passed_insn_idx {
            continue;
        }
        let target_block = insn_idx_to_block.get(&jit_entry_insn)
            .copied()
            .expect("we make a block for each jump target and \
                     each entry in the ISEQ opt_table is a jump target");
        // Load PC once at the start of the block, shared among all cases
        let pc = *pc.get_or_insert_with(|| fun.load_pc(entry_block));
        let expected_pc = fun.push_insn(entry_block, Insn::Const {
            val: Const::CPtr(unsafe { rb_iseq_pc_at_idx(fun.iseq, jit_entry_insn) } as *const u8),
        });
        let test_id = fun.push_insn(entry_block, Insn::IsBitEqual { left: pc, right: expected_pc });

        let next_insn_idx = **iter.peek().expect("last entry is skipped so there is always a next");
        let fall_through = fun.new_block(next_insn_idx);

        fun.push_insn(entry_block, Insn::CondBranch {
            val: test_id,
            if_true: BranchEdge { target: target_block, args: entry_state.as_args(self_param) },
            if_false: BranchEdge { target: fall_through, args: vec![] }
        });
        entry_block = fall_through;
    }

    // Terminate the block with a jump to the block with all optionals passed
    let target_block = insn_idx_to_block.get(&all_opts_passed_insn_idx)
        .copied()
        .expect("we make a block for each jump target and \
                 each entry in the ISEQ opt_table is a jump target");
    fun.push_insn(entry_block, Insn::Jump(BranchEdge { target: target_block, args: entry_state.as_args(self_param) }));
}

/// Compile initial locals for an entry_block for the interpreter
fn compile_entry_state(fun: &mut Function) -> (InsnId, FrameState) {
    let entry_block = fun.entry_block;
    fun.push_insn(entry_block, Insn::EntryPoint { jit_entry_idx: None });

    let iseq = fun.iseq;
    let params = unsafe { iseq.params() };
    let param_size = params.size.to_usize();
    let rest_param_idx = iseq_rest_param_idx(&params);

    let self_param = fun.load_self(entry_block);
    let mut entry_state = FrameState::new(iseq);
    // If the ISEQ does not escape EP, we can assume EP + 1 == SP
    // TODO: This should maybe also consider if the EP has historically been escaped in this iseq.
    // (see: https://github.com/Shopify/ruby/issues/774)
    let use_sp = !iseq_ep_starts_escaped(iseq);
    let mut base: Option<InsnId> = None;
    for local_idx in 0..num_locals(iseq) {
        if local_idx < param_size {
            let ep_offset = LocalEPOffset::from_local_idx(iseq, local_idx);
            let return_type = if Some(local_idx as i32) == rest_param_idx {
                types::ArrayExact
            } else {
                types::BasicObject
            };
            let recv = *base.get_or_insert_with(|| {
                if use_sp { fun.load_sp(entry_block) } else { fun.get_ep(entry_block, 0) }
            });
            let val = if use_sp {
                fun.get_local_from_sp(entry_block, iseq, recv, ep_offset, return_type)
            } else {
                fun.get_local_from_ep(entry_block, iseq, recv, ep_offset, 0, return_type)
            };
            entry_state.locals.push(val);
        } else {
            entry_state.locals.push(fun.push_insn(entry_block, Insn::Const { val: Const::Value(Qnil) }));
        }
    }
    (self_param, entry_state)
}

/// Compile a jit_entry_block
fn compile_jit_entry_block(fun: &mut Function, jit_entry_idx: usize, target_block: BlockId) {
    let jit_entry_block = fun.jit_entry_blocks[jit_entry_idx];
    fun.push_insn(jit_entry_block, Insn::EntryPoint { jit_entry_idx: Some(jit_entry_idx) });

    // Prepare entry_state with basic block params
    let (self_param, entry_state) = compile_jit_entry_state(fun, jit_entry_block, jit_entry_idx);
    fun.jit_entry_states.push(entry_state.clone());

    if get_option!(stats) {
        fun.count_iseq_calls(jit_entry_block);
    }
    // Jump to target_block
    fun.push_insn(jit_entry_block, Insn::Jump(BranchEdge { target: target_block, args: entry_state.as_args(self_param) }));
}

/// Compile params and initial locals for a jit_entry_block
fn compile_jit_entry_state(fun: &mut Function, jit_entry_block: BlockId, jit_entry_idx: usize) -> (InsnId, FrameState) {
    let iseq = fun.iseq;
    let args = ArgumentLayout::new(iseq, jit_entry_idx);
    // We don't need to check iseq_ep_starts_escaped() because we
    // don't compile JIT entries for ISEQ_TYPE_MAIN/ISEQ_TYPE_EVAL.
    let seen_ep_escape = iseq_seen_ep_escape(iseq);

    // For `def` methods on classes that can only produce heap (non-immediate)
    // instances, `self` is a HeapBasicObject. See `rb_zjit_iseq_self_is_heap_object_p`.
    let self_type = if fun.self_is_heap_object { types::HeapBasicObject } else { types::BasicObject };
    let self_param = fun.push_insn(jit_entry_block, Insn::LoadArg { idx: 0, id: FieldName::SelfParam, val_type: self_type });
    let mut entry_state = FrameState::new(iseq);
    let insn_idx = fun.blocks[jit_entry_block].insn_idx;
    entry_state.insn_idx = insn_idx.to_usize();
    entry_state.pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };
    let mut ep: Option<InsnId> = None;
    // The C arguments are the receiver, the packed arguments, and then the block handler.
    // Visit the locals in table order so the LoadArgs are emitted in that same order.
    for local_idx in 0..args.num_locals() {
        let local = if let Some(c_arg_idx) = args.native_arg_index(local_idx) {
            let id = unsafe { rb_zjit_local_id(iseq, local_idx.try_into().unwrap()) };
            let idx = u32::try_from(c_arg_idx).expect("argument index does not fit in u32");
            fun.push_insn(jit_entry_block, Insn::LoadArg { idx, id: id.into(), val_type: types::BasicObject })
        } else {
            // An optional parameter the caller omitted or a non-parameter local. Both start as nil.
            fun.push_insn(jit_entry_block, Insn::Const { val: Const::Value(Qnil) })
        };
        entry_state.locals.push(local);

        // Once an ISEQ has escaped EP, HIR getlocal may need to read from the
        // VM frame instead of FrameState. Direct JIT-to-JIT entry passes locals
        // as C arguments, so initialize the frame slots here before such reads.
        if seen_ep_escape {
            let ep_offset = LocalEPOffset::from_local_idx(iseq, local_idx);
            let local_id = unsafe { rb_zjit_local_id(iseq, local_idx.try_into().unwrap()) };
            let ep = *ep.get_or_insert_with(|| fun.get_ep(jit_entry_block, 0));
            fun.push_insn(jit_entry_block, Insn::StoreField {
                recv: ep,
                id: local_id.into(),
                offset: ep_offset.ep_disp(),
                val: local,
                num_bits: types::BasicObject.num_bits(),
            });
        }
    }
    (self_param, entry_state)
}

pub struct Dominators {
    /// Immediate dominator for each block, indexed by BlockId.
    /// idom(root) = root (self-loop is sentinel), idom[unreachable] == IDOM_NONE.
    idoms: Vec<BlockId>,
    cfi: ControlFlowInfo,
}

/// Sentinel value for "no idom computed yet".
const IDOM_NONE: BlockId = BlockId(u32::MAX);

impl Dominators {
    pub fn new(f: &Function) -> Self {
        let cfi = ControlFlowInfo::new(f);
        Self::with_cfi(f, cfi)
    }

    /// Compute immediate dominators using the "engineered algorithm" from
    /// Cooper, Harvey & Kennedy, "A Simple, Fast Dominance Algorithm" (2001),
    /// Figure 3: <https://www.cs.tufts.edu/~nr/cs257/archive/keith-cooper/dom14.pdf>
    pub fn with_cfi(f: &Function, cfi: ControlFlowInfo) -> Self {
        let rpo = cfi.reverse_post_order();
        let num_blocks = f.blocks.len();

        // Map BlockId -> RPO index for O(1) lookup in intersect.
        let mut rpo_order = vec![usize::MAX; num_blocks];
        for (idx, &block) in rpo.iter().enumerate() {
            rpo_order[block] = idx;
        }

        // Initialize idom: root's idom is itself, everything else is undefined.
        let mut idoms = vec![IDOM_NONE; num_blocks];
        let root = f.entries_block;
        idoms[root] = root;

        let mut changed = true;
        while changed {
            changed = false;
            for &block in rpo {
                if block == root { continue; }

                // Find the first predecessor that already has an idom computed.
                let preds = cfi.predecessors(block);
                let mut new_idom = IDOM_NONE;
                for &p in preds {
                    if idoms[p] != IDOM_NONE {
                        new_idom = p;
                        break;
                    }
                }
                if new_idom == IDOM_NONE { continue; }

                // Intersect with remaining processed predecessors.
                for &p in preds {
                    if p == new_idom { continue; }
                    if idoms[p] != IDOM_NONE {
                        new_idom = Self::intersect(&idoms, &rpo_order, p, new_idom);
                    }
                }

                if idoms[block] != new_idom {
                    idoms[block] = new_idom;
                    changed = true;
                }
            }
        }

        Self { idoms, cfi }
    }

    /// Walk up the dominator tree from two fingers until they meet.
    /// Uses RPO indices: a node with a *lower* RPO index is *higher* in the tree.
    fn intersect(idoms: &[BlockId], rpo_order: &[usize], mut b1: BlockId, mut b2: BlockId) -> BlockId {
        while b1 != b2 {
            while rpo_order[b1] > rpo_order[b2] {
                b1 = idoms[b1];
            }
            while rpo_order[b2] > rpo_order[b1] {
                b2 = idoms[b2];
            }
        }
        b1
    }

    /// Return the immediate dominator of `block`.
    pub fn idom(&self, block: BlockId) -> BlockId {
        self.idoms[block]
    }

    /// Return true if `left` is dominated by `right`.
    pub fn is_dominated_by(&self, left: BlockId, right: BlockId) -> bool {
        if self.idom(left) == IDOM_NONE { return false; }
        let mut block = left;
        loop {
            if block == right { return true; }
            if self.idom(block) == block { return false; }
            block = self.idom(block);
        }
    }

    /// Compute the full dominator set for `block` by walking the idom chain to the root.
    /// Returns dominators sorted by BlockId (ascending). Only used in tests;
    /// production code should use `idom()` or `is_dominated_by()` instead.
    pub fn dominators(&self, block: BlockId) -> Vec<BlockId> {
        let mut doms = Vec::new();
        if self.idom(block) != IDOM_NONE {
            let mut b = block;
            loop {
                doms.push(b);
                if self.idom(b) == b { break; }
                b = self.idom(b);
            }
        }
        doms.sort();
        doms
    }
}

pub struct ControlFlowInfo {
    num_blocks: usize,
    reverse_post_order: Vec<BlockId>,
    successor_map: HashMap<BlockId, Vec<BlockId>>,
    predecessor_map: HashMap<BlockId, Vec<BlockId>>,
}

impl ControlFlowInfo {
    pub fn new(function: &Function) -> Self {
        let mut successor_map: HashMap<BlockId, Vec<BlockId>> = HashMap::new();
        let mut predecessor_map: HashMap<BlockId, Vec<BlockId>> = HashMap::new();

        let reverse_post_order = function.reverse_post_order();
        for &block_id in &reverse_post_order {
            let mut successors: Vec<BlockId> = function.successors(block_id).collect();
            successors.dedup();

            // Update predecessors for successor blocks.
            for &succ_id in &successors {
                predecessor_map
                    .entry(succ_id)
                    .or_default()
                    .push(block_id);
            }

            // Store successors for this block.
            successor_map.insert(block_id, successors);
        }

        Self {
            num_blocks: function.num_blocks(),
            reverse_post_order,
            successor_map,
            predecessor_map,
        }
    }

    pub fn is_succeeded_by(&self, left: BlockId, right: BlockId) -> bool {
        self.successor_map.get(&right).is_some_and(|set| set.contains(&left))
    }

    pub fn is_preceded_by(&self, left: BlockId, right: BlockId) -> bool {
        self.predecessor_map.get(&right).is_some_and(|set| set.contains(&left))
    }

    pub fn predecessors(&self, block: BlockId) -> &[BlockId] {
        self.predecessor_map.get(&block).map(|v| v.as_slice()).unwrap_or(&[])
    }

    pub fn successors(&self, block: BlockId) -> &[BlockId] {
        self.successor_map.get(&block).map(|v| v.as_slice()).unwrap_or(&[])
    }

    pub fn num_blocks(&self) -> usize {
        self.num_blocks
    }

    pub fn reverse_post_order(&self) -> &[BlockId] {
        &self.reverse_post_order
    }
}

pub struct LoopInfo<'a> {
    cfi: &'a ControlFlowInfo,
    dominators: &'a Dominators,
    loop_depths: HashMap<BlockId, u32>,
    loop_headers: BlockSet,
    back_edge_sources: BlockSet,
}

impl<'a> LoopInfo<'a> {
    pub fn new(dominators: &'a Dominators) -> Self {
        let cfi = &dominators.cfi;
        let mut loop_headers: BlockSet = BlockSet::with_capacity(cfi.num_blocks());
        let mut loop_depths: HashMap<BlockId, u32> = HashMap::new();
        let mut back_edge_sources: BlockSet = BlockSet::with_capacity(cfi.num_blocks());
        let rpo = cfi.reverse_post_order();

        for &block in rpo {
            loop_depths.insert(block, 0);
        }

        // Collect loop headers.
        for &block in rpo {
            // Initialize the loop depths.
            for &predecessor in cfi.predecessors(block) {
                if dominators.is_dominated_by(predecessor, block) {
                    // Found a loop header, so then identify the natural loop.
                    loop_headers.insert(block);
                    back_edge_sources.insert(predecessor);
                    let loop_blocks = Self::find_natural_loop(cfi, block, predecessor);
                    // Increment the loop depth.
                    for loop_block in &loop_blocks {
                        *loop_depths.get_mut(loop_block).expect("Loop block should be populated.") += 1;
                    }
                }
            }
        }

        Self {
            cfi,
            dominators,
            loop_depths,
            loop_headers,
            back_edge_sources,
        }
    }

    fn find_natural_loop(
        cfi: &ControlFlowInfo,
        header: BlockId,
        back_edge_source: BlockId,
    ) -> HashSet<BlockId> {
        // todo(aidenfoxivey): Reimplement using BlockSet
        let mut loop_blocks = HashSet::new();
        let mut stack = vec![back_edge_source];

        loop_blocks.insert(header);
        loop_blocks.insert(back_edge_source);

        while let Some(block) = stack.pop() {
            for &pred in cfi.predecessors(block) {
                // Pushes to stack only if `pred` wasn't already in `loop_blocks`.
                if loop_blocks.insert(pred) {
                    stack.push(pred)
                }
            }
        }

        loop_blocks
    }

    pub fn loop_depth(&self, block: BlockId) -> u32 {
        self.loop_depths.get(&block).copied().unwrap_or(0)
    }

    pub fn is_back_edge_source(&self, block: BlockId) -> bool {
        self.back_edge_sources.get(block)
    }

    pub fn is_loop_header(&self, block: BlockId) -> bool {
        self.loop_headers.get(block)
    }
}

#[cfg(test)]
mod union_find_tests {
    use super::UnionFind;

    #[test]
    fn test_find_returns_self() {
        let mut uf = UnionFind::new();
        assert_eq!(uf.find(3usize), 3);
    }

    #[test]
    fn test_find_returns_target() {
        let mut uf = UnionFind::new();
        uf.make_equal_to(3, 4);
        assert_eq!(uf.find(3usize), 4);
    }

    #[test]
    fn test_find_with_unknown_element_returns_self() {
        let mut uf = UnionFind::new();
        assert_eq!(uf.find(10usize), 10);
    }

    #[test]
    fn test_find_halts_with_identity_make_equal_to() {
        let mut uf = UnionFind::<usize>::new();
        uf.make_equal_to(0, 0);
        assert_eq!(uf.find(0), 0);
    }

    #[test]
    fn test_find_returns_transitive_target() {
        let mut uf = UnionFind::new();
        uf.make_equal_to(3, 4);
        uf.make_equal_to(4, 5);
        assert_eq!(uf.find(3usize), 5);
        assert_eq!(uf.find(4usize), 5);
    }

    #[test]
    fn test_find_compresses_path() {
        let mut uf = UnionFind::new();
        uf.make_equal_to(3, 4);
        uf.make_equal_to(4, 5);
        assert_eq!(uf.at(3usize), 4);
        assert_eq!(uf.find(3usize), 5);
        assert_eq!(uf.at(3usize), 5);
    }

    #[test]
    fn test_make_equal_to_does_not_create_cycles() {
        let mut uf = UnionFind::new();
        uf.make_equal_to(3, 4);
        uf.make_equal_to(4, 5);
        uf.make_equal_to(5, 3);
        assert_eq!(uf.find(3usize), 5);
        assert_eq!(uf.find(4usize), 5);
        assert_eq!(uf.find(5usize), 5);
    }
}

#[cfg(test)]
mod rpo_tests {
    use super::*;

    #[test]
    fn one_block() {
        let mut function = Function::new(std::ptr::null());
        let entries = function.entries_block;
        let entry = function.entry_block;
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(entry, Insn::Return { val });
        function.seal_entries();
        assert_eq!(function.reverse_post_order(), vec![entries, entry]);
    }

    #[test]
    fn jump() {
        let mut function = Function::new(std::ptr::null());
        let entries = function.entries_block;
        let entry = function.entry_block;
        let exit = function.new_block(0);
        function.push_insn(entry, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        let val = function.push_insn(exit, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(exit, Insn::Return { val });
        function.seal_entries();
        assert_eq!(function.reverse_post_order(), vec![entries, entry, exit]);
    }

    #[test]
    fn diamond_iftrue() {
        let mut function = Function::new(std::ptr::null());
        let entries = function.entries_block;
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: side, args: vec![] },
            if_false: BranchEdge { target: exit, args: vec![] }
        });
        let val = function.push_insn(exit, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(exit, Insn::Return { val });
        function.seal_entries();
        assert_eq!(function.reverse_post_order(), vec![entries, entry, side, exit]);
    }

    #[test]
    fn diamond_iffalse() {
        let mut function = Function::new(std::ptr::null());
        let entries = function.entries_block;
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: exit, args: vec![] },
            if_false: BranchEdge { target: side, args: vec![] },
        });
        let val = function.push_insn(exit, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(exit, Insn::Return { val });
        function.seal_entries();
        assert_eq!(function.reverse_post_order(), vec![entries, entry, side, exit]);
    }

    #[test]
    fn a_loop() {
        let mut function = Function::new(std::ptr::null());
        let entries = function.entries_block;
        let entry = function.entry_block;
        function.push_insn(entry, Insn::Jump(BranchEdge { target: entry, args: vec![] }));
        function.seal_entries();
        assert_eq!(function.reverse_post_order(), vec![entries, entry]);
    }
}

#[cfg(test)]
mod validation_tests {
    use super::*;

    #[track_caller]
    fn assert_matches_err(res: Result<(), ValidationError>, expected: ValidationError) {
        match res {
            Err(validation_err) => {
                assert_eq!(validation_err, expected);
            }
            Ok(_) => panic!("Expected validation error"),
        }
    }

    #[test]
    fn one_block_no_terminator() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::BlockHasNoTerminator(entry));
    }

    #[test]
    fn one_block_terminator_not_at_end() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        let insn_id = function.push_insn(entry, Insn::Return { val });
        function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(entry, Insn::Unreachable);
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::TerminatorNotAtEnd(entry, insn_id, 1));
    }

    #[test]
    fn iftrue_mismatch_args() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        let fall_through = function.new_block(1);
        function.push_insn(fall_through, Insn::Unreachable);
        function.push_insn(side, Insn::Unreachable);
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: side, args: vec![val, val, val] },
            if_false: BranchEdge { target: fall_through, args: vec![] }
        });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::MismatchedBlockArity(entry, 0, 3));
    }

    #[test]
    fn iffalse_mismatch_args() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        let fall_through = function.new_block(1);
        function.push_insn(fall_through, Insn::Unreachable);
        function.push_insn(side, Insn::Unreachable);
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: fall_through, args: vec![] },
            if_false: BranchEdge { target: side, args: vec![val, val, val] },
        });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::MismatchedBlockArity(entry, 0, 3));
    }

    #[test]
    fn jump_mismatch_args() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let val = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(entry, Insn::Jump ( BranchEdge { target: side, args: vec![val, val, val] } ));
        function.push_insn(side, Insn::Unreachable);
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::MismatchedBlockArity(entry, 0, 3));
    }

    #[test]
    fn not_defined_within_bb() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        // Create an instruction without making it belong to anything.
        let dangling = function.new_insn(Insn::Const{val: Const::CBool(true)});
        let val = function.push_insn(function.entry_block, Insn::ArrayDup { val: dangling, state: InsnId(0) });
        function.push_insn(function.entry_block, Insn::Unreachable);
        function.seal_entries();
        assert_matches_err(function.validate_definite_assignment(), ValidationError::OperandNotDefined(entry, val, dangling));
    }

    #[test]
    fn using_non_output_insn() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let const_ = function.push_insn(function.entry_block, Insn::Const{val: Const::CBool(true)});
        // Ret is a non-output instruction.
        let ret = function.push_insn(function.entry_block, Insn::Return { val: const_ });
        let val = function.push_insn(function.entry_block, Insn::ArrayDup { val: ret, state: InsnId(0) });
        function.push_insn(function.entry_block, Insn::Unreachable);
        function.seal_entries();
        assert_matches_err(function.validate_definite_assignment(), ValidationError::OperandNotDefined(entry, val, ret));
    }

    #[test]
    fn not_dominated_by_diamond() {
        // This tests that one branch is missing a definition which fails.
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        let v0 = function.push_insn(side, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(3)) });
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        let val1 = function.push_insn(entry, Insn::Const { val: Const::CBool(false) });
        function.push_insn(entry, Insn::CondBranch {
            val: val1,
            if_true: BranchEdge { target: exit, args: vec![] },
            if_false: BranchEdge { target: side, args: vec![] },
        });
        let val2 = function.push_insn(exit, Insn::ArrayDup { val: v0, state: v0 });
        let const_ = function.push_insn(exit, Insn::Const{val: Const::CBool(true)});
        function.push_insn(exit, Insn::Return { val: const_ });

        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
            assert_matches_err(function.validate_definite_assignment(), ValidationError::OperandNotDefined(exit, val2, v0));
        });
    }

    #[test]
    fn dominated_by_diamond() {
        // This tests that both branches with a definition succeeds.
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        let v0 = function.push_insn(entry, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(3)) });
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        let val = function.push_insn(entry, Insn::Const { val: Const::CBool(false) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: exit, args: vec![] },
            if_false: BranchEdge { target: side, args: vec![] }
        });
        let _val = function.push_insn(exit, Insn::ArrayDup { val: v0, state: v0 });
        let const_ = function.push_insn(exit, Insn::Const{val: Const::CBool(true)});
        function.push_insn(exit, Insn::Return { val: const_ });
        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
            // Just checking that we don't panic.
            assert!(function.validate_definite_assignment().is_ok());
        });
    }

    // A `CondBranchHasType` whose `val` has been refined to a disjoint type is
    // `Empty` (Bottom): an impossible value, so the branch is dead. `infer_types`
    // uses `could_be` and so marks neither edge reachable (both params stay
    // `Empty`), and `fold_constants` folds the branch to `Unreachable` to match.
    #[test]
    fn condbranchhastype_bottom_val_folds_to_unreachable() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let if_true = function.new_block(0);
        let if_false = function.new_block(0);
        let p_true = function.push_insn(if_true, Insn::Param);
        function.push_insn(if_true, Insn::Return { val: p_true });
        let p_false = function.push_insn(if_false, Insn::Param);
        function.push_insn(if_false, Insn::Return { val: p_false });
        // Refine a nil to Fixnum: NilClass ∩ Fixnum = Empty (Bottom).
        let nil = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        let bottom = function.push_insn(entry, Insn::RefineType { val: nil, new_type: types::Fixnum });
        let arg = function.push_insn(entry, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(3)) });
        function.push_insn(entry, Insn::CondBranchHasType(Box::new(CondBranchHasTypeData {
            val: bottom,
            expected: types::Fixnum,
            if_true: BranchEdge { target: if_true, args: vec![arg] },
            if_false: BranchEdge { target: if_false, args: vec![arg] },
        })));
        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
            assert!(function.type_of(bottom).bit_equal(types::Empty), "refine to disjoint type should be Bottom");
            // `could_be`-only means neither edge is reachable, so both params are Empty.
            assert!(function.type_of(p_true).bit_equal(types::Empty),
                "if_true param should be Empty, got {}", function.type_of(p_true));
            assert!(function.type_of(p_false).bit_equal(types::Empty),
                "if_false param should be Empty, got {}", function.type_of(p_false));
            // The dead branch folds to Unreachable, agreeing with infer_types.
            function.fold_constants();
            let last = *function.blocks[entry].insns.last().unwrap();
            assert!(matches!(function.find_ref(last), Insn::Unreachable),
                "expected entry terminator to fold to Unreachable");
        });
    }

    #[test]
    fn instruction_appears_twice_in_same_block() {
        let mut function = Function::new(std::ptr::null());
        let block = function.new_block(0);
        function.push_insn(function.entry_block, Insn::Jump(BranchEdge { target: block, args: vec![] }));
        let val = function.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn_id(block, val);
        function.push_insn(block, Insn::Return { val });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::DuplicateInstruction(block, val));
    }

    #[test]
    fn instruction_appears_twice_with_different_ids() {
        let mut function = Function::new(std::ptr::null());
        let block = function.new_block(0);
        function.push_insn(function.entry_block, Insn::Jump(BranchEdge { target: block, args: vec![] }));
        let val0 = function.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
        let val1 = function.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
        function.make_equal_to(val1, val0);
        function.push_insn(block, Insn::Return { val: val0 });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::DuplicateInstruction(block, val0));
    }

    #[test]
    fn instruction_appears_twice_in_different_blocks() {
        let mut function = Function::new(std::ptr::null());
        let block = function.new_block(0);
        function.push_insn(function.entry_block, Insn::Jump(BranchEdge { target: block, args: vec![] }));
        let val = function.push_insn(block, Insn::Const { val: Const::Value(Qnil) });
        let exit = function.new_block(0);
        function.push_insn(block, Insn::Jump(BranchEdge { target: exit, args: vec![] }));
        function.push_insn_id(exit, val);
        function.push_insn(exit, Insn::Return { val });
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::DuplicateInstruction(exit, val));
    }

    #[test]
    fn irreducible_loop() {
        // left and right jump to each other and both are reachable from the
        // entry block: a loop with two entry points. Neither block dominates
        // the other, so the CFG is irreducible.
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let left = function.new_block(0);
        let right = function.new_block(0);
        let val = function.push_insn(entry, Insn::Const { val: Const::CBool(true) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: left, args: vec![] },
            if_false: BranchEdge { target: right, args: vec![] },
        });
        function.push_insn(left, Insn::Jump(BranchEdge { target: right, args: vec![] }));
        function.push_insn(right, Insn::Jump(BranchEdge { target: left, args: vec![] }));
        function.seal_entries();
        assert_matches_err(function.validate(), ValidationError::IrreducibleLoopEdge(left, right));
    }

    // The heap-fields pointer (`as_heap`, a CPtr) and the first embedded
    // instance variable both live at ROBJECT_OFFSET_AS_HEAP_FIELDS ==
    // ROBJECT_OFFSET_AS_ARY == 0x10 on a Ruby object. They are distinct fields
    // with incompatible value types that happen to share a base and an offset.
    // Since we could end up with two `LoadField` on different shape types
    // (e.g., as the result of inlining), `optimize_load_store` must not satisfy
    // one load from another cached load with a different return type. The fault
    // surfaces here as the forwarded value flowing into a `Return` with the
    // wrong type (`CPtr` rather than `BasicObject`).
    #[test]
    fn optimize_load_store_does_not_alias_loads_with_incompatible_return_types() {
        assert_eq!(ROBJECT_OFFSET_AS_HEAP_FIELDS, ROBJECT_OFFSET_AS_ARY,
            "Conflicting field offsets changed, rendering the rest of this test incorrect");

        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let recv = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.load_field(entry, recv, FieldName::as_heap, ROBJECT_OFFSET_AS_HEAP_FIELDS, types::CPtr);
        let ivar = function.load_field(entry, recv, FieldName::Id(ID(1)), ROBJECT_OFFSET_AS_ARY, types::BasicObject);
        function.push_insn(entry, Insn::Return { val: ivar });
        function.seal_entries();

        function.infer_types();
        function.optimize_load_store();

        assert!(
            function.validate().is_ok(),
            "optimize_load_store aliased two loads with different return types: {:?}",
            function.validate(),
        );
    }

    #[test]
    fn optimize_load_store_does_not_alias_loads_with_compatible_return_types() {
        assert_eq!(ROBJECT_OFFSET_AS_HEAP_FIELDS, ROBJECT_OFFSET_AS_ARY,
                   "Conflicting field offsets changed, rendering the rest of this test incorrect");

        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let recv = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        function.load_field(entry, recv, FieldName::as_heap, ROBJECT_OFFSET_AS_HEAP_FIELDS, types::BasicObject);
        let ivar = function.load_field(entry, recv, FieldName::Id(ID(1)), ROBJECT_OFFSET_AS_ARY, types::Array);
        function.push_insn(entry, Insn::Return { val: ivar });
        function.seal_entries();

        function.infer_types();
        function.optimize_load_store();

        assert!(
            function.validate().is_ok(),
            "optimize_load_store failed to alias two loads with different, but compatible, return types: {:?}",
            function.validate(),
        );
    }
}

#[cfg(test)]
mod infer_tests {
    use super::*;

    #[track_caller]
    fn assert_subtype(left: Type, right: Type) {
        assert!(left.is_subtype(right), "{left} is not a subtype of {right}");
    }

    #[track_caller]
    fn assert_bit_equal(left: Type, right: Type) {
        assert!(left.bit_equal(right), "{left} != {right}");
    }

    #[test]
    fn test_const() {
        let mut function = Function::new(std::ptr::null());
        let val = function.push_insn(function.entry_block, Insn::Const { val: Const::Value(Qnil) });
        function.push_insn(function.entry_block, Insn::Unreachable);
        assert_bit_equal(function.infer_type(val), types::NilClass);
    }

    #[test]
    fn test_nil() {
        crate::cruby::with_rubyvm(|| {
            let mut function = Function::new(std::ptr::null());
            let nil = function.push_insn(function.entry_block, Insn::Const { val: Const::Value(Qnil) });
            let val = function.push_insn(function.entry_block, Insn::Test { val: nil });
            function.push_insn(function.entry_block, Insn::Unreachable);
            function.seal_entries();
            function.infer_types();
            assert_bit_equal(function.type_of(val), Type::from_cbool(false));
        });
    }

    #[test]
    fn test_false() {
        crate::cruby::with_rubyvm(|| {
            let mut function = Function::new(std::ptr::null());
            let false_ = function.push_insn(function.entry_block, Insn::Const { val: Const::Value(Qfalse) });
            let val = function.push_insn(function.entry_block, Insn::Test { val: false_ });
            function.push_insn(function.entry_block, Insn::Unreachable);
            function.seal_entries();
            function.infer_types();
            assert_bit_equal(function.type_of(val), Type::from_cbool(false));
        });
    }

    #[test]
    fn test_truthy() {
        crate::cruby::with_rubyvm(|| {
            let mut function = Function::new(std::ptr::null());
            let true_ = function.push_insn(function.entry_block, Insn::Const { val: Const::Value(Qtrue) });
            let val = function.push_insn(function.entry_block, Insn::Test { val: true_ });
            function.push_insn(function.entry_block, Insn::Unreachable);
            function.seal_entries();
            function.infer_types();
            assert_bit_equal(function.type_of(val), Type::from_cbool(true));
        });
    }

    #[test]
    fn newarray() {
        let mut function = Function::new(std::ptr::null());
        // Fake FrameState index of 0usize
        let val = function.push_insn(function.entry_block, Insn::NewArray { elements: vec![], state: InsnId(0) });
        assert_bit_equal(function.infer_type(val), types::ArrayExact);
    }

    #[test]
    fn arraydup() {
        let mut function = Function::new(std::ptr::null());
        // Fake FrameState index of 0usize
        let arr = function.push_insn(function.entry_block, Insn::NewArray { elements: vec![], state: InsnId(0) });
        let val = function.push_insn(function.entry_block, Insn::ArrayDup { val: arr, state: InsnId(0) });
        assert_bit_equal(function.infer_type(val), types::ArrayExact);
    }

    #[test]
    fn diamond_iffalse_merge_fixnum() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        let v0 = function.push_insn(side, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(3)) });
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![v0] }));
        let val = function.push_insn(entry, Insn::Const { val: Const::CBool(false) });
        let v1 = function.push_insn(entry, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(4)) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: exit, args: vec![v1] },
            if_false: BranchEdge { target: side, args: vec![] },
        });
        let param = function.push_insn(exit, Insn::Param);
        function.push_insn(exit, Insn::Unreachable);
        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
        });
        assert_bit_equal(function.type_of(param), Type::fixnum(3));
    }

    #[test]
    fn self_loop_param_rotation_reaches_full_union() {
        // bb_entry:  jump bb_loop(c1, c2, c3, c4)   // 4 distinct types
        // bb_loop(p1, p2, p3, p4):
        //   jump bb_loop(p2, p3, p4, p1)            // 4-cycle rotation
        //
        // Every param transitively flows into every other across enough trips
        // around the loop, so the fixpoint for every param is the full union
        // of all four input types. The fixpoint loop must not exit while a
        // branch arm is still widening a param's type.
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let loop_block = function.new_block(0);

        let c1 = function.push_insn(entry, Insn::Const { val: Const::Value(Qtrue) });
        let c2 = function.push_insn(entry, Insn::Const { val: Const::Value(Qfalse) });
        let c3 = function.push_insn(entry, Insn::Const { val: Const::Value(Qnil) });
        let c4 = function.push_insn(entry, Insn::Const { val: Const::Value(VALUE::fixnum_from_usize(7)) });
        function.push_insn(entry, Insn::Jump(BranchEdge {
            target: loop_block,
            args: vec![c1, c2, c3, c4],
        }));

        let p1 = function.push_insn(loop_block, Insn::Param);
        let p2 = function.push_insn(loop_block, Insn::Param);
        let p3 = function.push_insn(loop_block, Insn::Param);
        let p4 = function.push_insn(loop_block, Insn::Param);
        function.push_insn(loop_block, Insn::Jump(BranchEdge {
            target: loop_block,
            args: vec![p2, p3, p4, p1],
        }));

        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
        });

        let full = types::TrueClass
            .union(types::FalseClass)
            .union(types::NilClass)
            .union(types::Fixnum);
        assert_bit_equal(function.type_of(p1), full);
        assert_bit_equal(function.type_of(p2), full);
        assert_bit_equal(function.type_of(p3), full);
        assert_bit_equal(function.type_of(p4), full);
    }

    #[test]
    fn diamond_iffalse_merge_bool() {
        let mut function = Function::new(std::ptr::null());
        let entry = function.entry_block;
        let side = function.new_block(0);
        let exit = function.new_block(0);
        let v0 = function.push_insn(side, Insn::Const { val: Const::Value(Qtrue) });
        function.push_insn(side, Insn::Jump(BranchEdge { target: exit, args: vec![v0] }));
        let val = function.push_insn(entry, Insn::Const { val: Const::CBool(false) });
        let v1 = function.push_insn(entry, Insn::Const { val: Const::Value(Qfalse) });
        function.push_insn(entry, Insn::CondBranch {
            val,
            if_true: BranchEdge { target: exit, args: vec![v1] },
            if_false: BranchEdge { target: side, args: vec![] },
        });
        let param = function.push_insn(exit, Insn::Param);
        function.push_insn(exit, Insn::Unreachable);
        function.seal_entries();
        crate::cruby::with_rubyvm(|| {
            function.infer_types();
            assert_bit_equal(function.type_of(param), types::TrueClass);
        });
    }
}
