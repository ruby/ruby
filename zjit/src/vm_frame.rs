//! Typed views of the interpreter's frame layout.
//!
//! JIT code shares its frames with the interpreter, so it reads and writes the same
//! `rb_control_frame_t` fields, environment slots, and VM stack slots that `vm_push_frame()`
//! lays out. Getting one of those offsets wrong corrupts the frame, so this module is the one
//! place that turns those locations into byte displacements. Callers name the slot they mean
//! instead of repeating the pointer arithmetic. The control frame offsets and environment
//! indexes come from the bindgen definitions rather than from hand-copied numbers.
//!
//! Code generation uses these helpers to build operands. The function stub's exit path also uses
//! them at run time, when it restores the callee's locals for the interpreter.
//!
//! See [`FrameLayout`] for a diagram of a frame and where its EP and BP point.

use std::fmt;
use std::mem::{offset_of, size_of};
use std::num::TryFromIntError;
use std::ops::{Range, SubAssign};

use crate::backend::lir::{CFP, Opnd, SP};
use crate::cast::IntoUsize;
use crate::cruby::{
    IseqAccess, IseqPtr, SIZEOF_VALUE, SIZEOF_VALUE_I32, VALUE, VALUE_BITS, VM_ENV_DATA_INDEX_FLAGS,
    VM_ENV_DATA_INDEX_ME_CREF, VM_ENV_DATA_INDEX_SPECVAL, VM_ENV_DATA_SIZE, get_iseq_body_local_table_size,
    rb_control_frame_t, rb_get_iseq_flags_forwardable,
};
use crate::hir::get_arg;

/// Converts an index in VALUE slots into a byte displacement from a `VALUE *`.
const fn slot_disp(idx: i32) -> i32 {
    idx * SIZEOF_VALUE_I32
}

/// Identifies a fixed slot in the frame environment, independent of the local table size.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum EnvField {
    MeCref,
    Specval,
    Flags,
}

impl EnvField {
    /// Returns the field's slot relative to EP.
    fn slot(self) -> EPSlot {
        EPSlot(match self {
            Self::MeCref => VM_ENV_DATA_INDEX_ME_CREF,
            Self::Specval => VM_ENV_DATA_INDEX_SPECVAL,
            Self::Flags => i32::try_from(VM_ENV_DATA_INDEX_FLAGS).unwrap(),
        })
    }

    /// Returns the field's byte displacement from EP.
    pub fn disp(self) -> i32 {
        self.slot().disp()
    }
}

/// The number of slots from a frame's EP up to its BP, for as long as the frame's environment
/// is on the stack. `vm_push_frame()` sets `cfp->ep` to `sp - 1`, so BP is the slot right after
/// EP. This converts between EP-relative and BP-relative slot indexes.
const EP_TO_BP_SLOTS: i32 = 1;

/// Identifies a slot by its index relative to an EP, counted in `VALUE`s. Index 0 is the flags
/// slot, and the other environment data fields and the locals have negative indexes.
///
/// This and [`BPSlot`] are types of their own so that neither can be passed for the other, or
/// for a byte displacement. An `EPSlot` converts to an operand holding its index, which is what
/// C functions that index an environment take, such as `rb_vm_env_write()`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EPSlot(i32);

impl EPSlot {
    /// Returns the slot's byte displacement from EP.
    const fn disp(self) -> i32 {
        slot_disp(self.0)
    }

    /// Returns the same slot relative to the frame's BP, while its environment is on the stack.
    const fn to_bp(self) -> BPSlot {
        BPSlot(self.0 - EP_TO_BP_SLOTS)
    }
}

impl From<EPSlot> for Opnd {
    fn from(slot: EPSlot) -> Self {
        slot.0.into()
    }
}

/// Identifies a VM stack slot by its index relative to BP, counted in `VALUE`s. Index 0 is the
/// bottom of the frame's operand stack, and its environment and locals have negative indexes.
///
/// ZJIT keeps BP in its SP register, so [`sp_slot`] takes a `BPSlot`. A `usize` count of slots
/// above BP converts to a `BPSlot`. A signed integer could be an EP-relative index or a byte
/// displacement, so there's no conversion from `i32`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BPSlot(i32);

impl BPSlot {
    /// Returns the slot's byte displacement from BP.
    const fn disp(self) -> i32 {
        slot_disp(self.0)
    }

    /// Returns the same slot relative to the frame's EP, while its environment is on the stack.
    const fn to_ep(self) -> EPSlot {
        EPSlot(self.0 + EP_TO_BP_SLOTS)
    }

    /// Returns the slot's address in a frame whose BP is `bp`.
    ///
    /// # Safety
    ///
    /// The slot has to be within the VM stack that `bp` points into.
    pub unsafe fn ptr_from(self, bp: *mut VALUE) -> *mut VALUE {
        unsafe { bp.offset(isize::try_from(self.0).unwrap()) }
    }
}

impl TryFrom<usize> for BPSlot {
    type Error = TryFromIntError;

    fn try_from(slots_above_bp: usize) -> Result<Self, Self::Error> {
        i32::try_from(slots_above_bp).map(BPSlot)
    }
}

impl SubAssign<usize> for BPSlot {
    /// Moves down the VM stack by a count of slots.
    fn sub_assign(&mut self, slots: usize) {
        self.0 -= i32::try_from(slots).expect("VM stack slot count does not fit in i32");
    }
}

/// Returns the number of slots between the start of a frame's local table and its BP. That's
/// the local table followed by the environment data.
///
/// Both [`FrameLayout`] and [`locals_base_bp_slot`] go through this. The first places a frame
/// for the caller and the second finds its locals for the callee, so sharing the calculation is
/// what keeps the two in agreement.
fn locals_to_bp_slots(local_table_size: usize) -> usize {
    local_table_size + VM_ENV_DATA_SIZE.to_usize()
}

/// Returns the slot index, relative to BP, of the start of a frame's local table. Unlike
/// [`local_idx_to_bp_slot`], this has an answer for an ISEQ without any locals.
pub fn locals_base_bp_slot(local_table_size: usize) -> BPSlot {
    BPSlot(-i32::try_from(locals_to_bp_slots(local_table_size)).expect("local table does not fit in i32"))
}

/// Returns the slot index, relative to BP, of the local variable at `local_idx` in a frame whose
/// ISEQ has `local_table_size` locals. The result is negative because locals sit below BP.
fn local_idx_to_bp_slot(local_table_size: usize, local_idx: usize) -> BPSlot {
    assert!(local_idx < local_table_size, "local {local_idx} is outside the {local_table_size} locals");
    BPSlot(locals_base_bp_slot(local_table_size).0 + i32::try_from(local_idx).unwrap())
}

/// The distance in `VALUE` slots from EP down to a local. Bytecode uses a positive offset
/// where an environment access needs a negative index: operand 3 addresses `ep[-3]`.
#[derive(Clone, Copy, Debug)]
pub struct LocalEPOffset(u32);

impl fmt::Display for LocalEPOffset {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        self.0.fmt(f)
    }
}

impl LocalEPOffset {
    fn new(offset: u32) -> Self {
        assert!(offset >= VM_ENV_DATA_SIZE, "EP offset does not address a local");
        Self(offset)
    }

    /// Decodes a bytecode operand. Panics if it doesn't fit in a `u32` or if it addresses
    /// the environment data instead of a local.
    pub fn from_operand(operand: VALUE) -> Self {
        Self::new(operand.as_u32())
    }

    /// Decodes argument `arg_idx` of the YARV instruction at `pc`, like [`Self::from_operand`].
    pub fn from_insn_arg(pc: *const VALUE, arg_idx: isize) -> Self {
        Self::from_operand(get_arg(pc, arg_idx))
    }

    /// Returns the bytecode offset for `local_idx` in the ISEQ that owns the local.
    pub fn from_local_idx(iseq: IseqPtr, local_idx: usize) -> Self {
        let size = unsafe { get_iseq_body_local_table_size(iseq) }.to_usize();
        let slot = local_idx_to_bp_slot(size, local_idx).to_ep();
        // Bytecode counts slots down from EP, so the offset is the negative of the slot index.
        Self::new(u32::try_from(-slot.0).expect("local slot is above EP"))
    }

    /// Returns the index in the owning ISEQ's local table. The last local is just below
    /// the environment data, so each additional slot below EP moves one local toward index 0.
    ///
    /// ```text
    ///                                           | VM_ENV_DATA_SIZE |
    ///                                           v                  v
    /// low addr <+-------+-------+-------+-------+----------+-------+
    ///           |local 0|local 1|  ...  |local n|   ....   | flags |
    ///           +-------+-------+-------+-------+----------+-------+
    ///           ^       ^                       ^          ^
    ///           +-------+---local_table_size----+          +--cfp->ep
    ///                   |                                  |
    ///                   +------------ep_offset-------------+
    /// ```
    ///
    /// See `local_var_name()` and its callers in `iseq.c` for the interpreter's calculation.
    pub fn to_local_idx(self, iseq: IseqPtr) -> usize {
        let size = unsafe { get_iseq_body_local_table_size(iseq) };
        let from_last = self.0 - VM_ENV_DATA_SIZE;
        size.checked_sub(from_last + 1).expect("EP offset is below the local table").to_usize()
    }

    /// Returns the signed slot index relative to EP, as used by `rb_vm_env_write()`.
    pub fn ep_slot(self) -> EPSlot {
        EPSlot(-i32::try_from(self.0).expect("local EP offset does not fit in i32"))
    }

    /// Returns the local's byte displacement from EP.
    pub fn ep_disp(self) -> i32 {
        self.ep_slot().disp()
    }

    /// Returns the local's byte displacement from BP. HIR construction checks `ep_escaped`
    /// before using BP because an escaped environment's locals are no longer on the VM stack.
    pub fn bp_disp(self) -> i32 {
        self.ep_slot().to_bp().disp()
    }
}

/// Converts a struct size or field offset into a displacement. `try_from` isn't usable in a
/// `const fn`, so this checks the range by hand before narrowing.
const fn struct_disp(bytes: usize) -> i32 {
    assert!(bytes <= i32::MAX as usize);
    bytes as i32
}

/// Returns the VM stack slot at `slot` as a memory operand addressed from the SP register. `slot`
/// is a [`BPSlot`] or an unsigned count of slots above the SP register. Slot 0 is the bottom of
/// the current frame's operand stack, and negative indexes reach into its environment.
///
/// Pass the result to `lea` when you want the address of the slot rather than its contents.
pub fn sp_slot(slot: impl TryInto<BPSlot>) -> Opnd {
    let slot = slot.try_into().unwrap_or_else(|_| panic!("VM stack slot index does not fit in i32"));
    Opnd::mem(VALUE_BITS, SP, slot.disp())
}

/// Addresses an `rb_control_frame_t` relative to the CFP register. Each accessor returns the
/// memory operand for one field.
#[derive(Clone, Copy, Debug)]
pub struct ControlFrame {
    /// The offset in bytes from the CFP register to the control frame.
    disp: i32,
}

impl ControlFrame {
    /// This is `sizeof(rb_control_frame_t)`: how far the CFP register moves when switching to or
    /// from a frame that runs an ISEQ.
    pub const SIZE: usize = size_of::<rb_control_frame_t>();

    /// Addresses the frame the CFP register points at.
    pub const CURRENT: ControlFrame = ControlFrame { disp: 0 };

    /// Addresses the frame one push below [`ControlFrame::CURRENT`]. Control frames grow toward lower
    /// addresses, so a callee's frame is written there while the CFP register still points at the
    /// caller's. The register then switches to a frame that runs an ISEQ, but it stays on the
    /// caller's frame for a C call, which only publishes the C frame to `ec->cfp`.
    pub const CALLEE: ControlFrame = ControlFrame { disp: -struct_disp(ControlFrame::SIZE) };

    /// Returns the operand at the start of the control frame. Pass it to `lea` to get the frame's
    /// address, which is what `ec->cfp` holds while the frame is current.
    pub fn base(self) -> Opnd {
        self.field(0)
    }

    /// Returns the operand for `cfp->pc`.
    pub fn pc(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, pc))
    }

    /// Returns the operand for `cfp->sp`.
    pub fn sp(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, sp))
    }

    /// Returns the operand for `cfp->self`.
    pub fn self_(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, self_))
    }

    /// Returns the operand for `cfp->ep`.
    pub fn ep(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, ep))
    }

    /// Returns the operand for `cfp->block_code`.
    pub fn block_code(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, block_code))
    }

    /// Returns the operand for `cfp->jit_return`. Unlike the other fields, what this one holds
    /// is ZJIT's own convention rather than part of the interpreter's frame layout. ZJIT stores
    /// the address one slot above the frame's JITFrame slot on the native stack, or
    /// `ZJIT_JIT_RETURN_C_FRAME` for a C frame, and `CFP_ZJIT_FRAME()` decodes it.
    pub fn jit_return(self) -> Opnd {
        self.field(offset_of!(rb_control_frame_t, jit_return))
    }

    fn field(self, offset: usize) -> Opnd {
        Opnd::mem(VALUE_BITS, CFP, self.disp + struct_disp(offset))
    }
}

/// Addresses an environment through an EP held in an operand. Each accessor returns the memory
/// operand for one slot of the environment.
#[derive(Clone, Copy, Debug)]
pub struct EP(pub Opnd);

impl EP {
    /// Returns the operand for `ep[VM_ENV_DATA_INDEX_SPECVAL]`. For a local EP, that slot holds the
    /// block handler, except in a top-level or class frame, which keeps its box there. For any
    /// other EP, it holds the tagged EP of the enclosing scope.
    pub fn specval(self) -> Opnd {
        Opnd::mem(VALUE_BITS, self.0, EnvField::Specval.disp())
    }

    /// Returns the operand for `ep[VM_ENV_DATA_INDEX_FLAGS]`.
    pub fn flags(self) -> Opnd {
        Opnd::mem(VALUE_BITS, self.0, EnvField::Flags.disp())
    }

    /// Returns the operand for the local at the given bytecode offset.
    pub fn local(self, ep_offset: LocalEPOffset) -> Opnd {
        Opnd::mem(VALUE_BITS, self.0, ep_offset.ep_disp())
    }
}

/// Describes where a frame that's about to be pushed sits on the VM stack, in slots above the
/// caller's SP register. This mirrors what `vm_push_frame()` computes from `sp` and `local_size`.
///
/// A frame at push, before its environment escapes, with `VALUE` addresses growing to the right:
///
/// ```text
///   |<------- locals ------->|<---- VM_ENV_DATA_SIZE --->|<-- operand stack -->
///   +---------+-----+--------+---------+---------+-------+---------+-----+
///   | local 0 | ... | local n| me/cref | specval | flags | stack 0 | ... |
///   +---------+-----+--------+---------+---------+-------+---------+-----+
///                                                ^       ^
///                                                EP      BP
/// ```
///
/// At push, EP (`cfp->ep`) points at the flags slot and BP points one slot above it, where
/// `vm_push_frame()` would set `cfp->sp`. ZJIT can defer writing that field, so it keeps BP in its
/// SP register while the frame runs. If the environment escapes, `cfp->ep` follows the locals to
/// the heap, but BP stays on the stack. Locals then have to be accessed through EP, not BP.
///
/// The caller builds one layout per call and uses it to write the frame, to store any forwarded
/// arguments, and to move the SP register. Since they all come from the same layout, they can't
/// disagree about where the frame is. A call to a C function only writes the frame, since the SP
/// register keeps the caller's BP for the whole call.
#[derive(Clone, Copy, Debug)]
pub struct FrameLayout {
    /// The lowest slot the new frame occupies, as an index above the caller's SP register.
    base: usize,
    /// How many caller arguments sit below the local table. Only a forwardable callee has any.
    forwarded_argc: usize,
    /// The number of entries in the callee's local table. This is `None` for a C frame, which
    /// has no ISEQ and so no local table.
    local_table_size: Option<usize>,
}

impl FrameLayout {
    /// Lays out a C frame whose environment data starts `base` slots above the caller's SP
    /// register. A C frame has no locals, so nothing sits below the environment data.
    pub fn for_cfunc(base: usize) -> Self {
        FrameLayout { base, forwarded_argc: 0, local_table_size: None }
    }

    /// Lays out a frame for a call to `iseq` with `argc` arguments. The frame's lowest slot is
    /// `base` slots above the caller's SP register. The local table size and whether the callee is
    /// forwardable are read from the ISEQ, so a caller can't pass in values that disagree with it.
    ///
    /// `vm_call_iseq_forwardable()` keeps the caller's arguments below the local table of a
    /// `def foo(...)` callee, so a forwardable callee gets `argc` slots reserved for them.
    pub fn for_iseq(base: usize, iseq: IseqPtr, argc: usize) -> Self {
        let local_table_size = unsafe { get_iseq_body_local_table_size(iseq) }.to_usize();
        let forwarded_argc = if unsafe { rb_get_iseq_flags_forwardable(iseq) } { argc } else { 0 };
        FrameLayout { base, forwarded_argc, local_table_size: Some(local_table_size) }
    }

    /// Returns whether the frame runs an ISEQ. A C frame doesn't, and is initialized differently.
    pub fn has_iseq(self) -> bool {
        self.local_table_size.is_some()
    }

    /// Returns the operand for forwarded argument `idx`. The interpreter reads these slots from the
    /// VM stack in `vm_adjust_stack_forwarding()`, so they have to be written before the call.
    pub fn forwarded_arg(self, idx: usize) -> Opnd {
        assert!(idx < self.forwarded_argc, "argument {idx} is outside the {} forwarded arguments", self.forwarded_argc);
        sp_slot(self.base + idx)
    }

    /// Returns the operand for `field` in the new frame's environment.
    pub fn env_slot(self, field: EnvField) -> Opnd {
        // The field slot is relative to the callee's BP after `to_bp()`. `frame_bp` locates
        // that BP relative to the caller's BP, which is still in the SP register.
        let frame_bp = BPSlot::try_from(self.sp_idx()).expect("frame layout does not fit in i32");
        sp_slot(BPSlot(frame_bp.0 + field.slot().to_bp().0))
    }

    /// Returns the flags slot, where the new frame's EP points. Pass it to `lea` to get `cfp->ep`.
    pub fn ep(self) -> Opnd {
        self.env_slot(EnvField::Flags)
    }

    /// Returns the new frame's BP slot. Pass it to `lea` to get the frame's initial `cfp->sp`.
    pub fn sp(self) -> Opnd {
        sp_slot(self.sp_idx())
    }

    /// Returns the distance in bytes from the caller's SP register to the new frame's BP, which
    /// is how far the SP register moves when switching to a frame that runs an ISEQ.
    pub fn sp_offset(self) -> usize {
        self.sp_idx() * SIZEOF_VALUE
    }

    /// Returns the slot index of the new frame's BP, which is right above the environment data.
    fn sp_idx(self) -> usize {
        self.base + self.forwarded_argc + locals_to_bp_slots(self.local_table_size.unwrap_or(0))
    }
}

/// Maps the native arguments of a direct call to the callee's interpreter locals.
///
/// Argument zero is `self`. The rest are the callee's parameters in local table order, without
/// the optional parameters the caller omitted. If the callee has a block parameter, it's a
/// parameter like any other, and its argument is always the last one. That's the block handler,
/// or nil if the callee is a bmethod. For `def f(...)`, the only parameter is the callinfo. The
/// forwarded values below the local table aren't native arguments.
///
/// An argument's number isn't its local table index once optional parameters are omitted. Given
/// `def f(a = 0, k:)`, `f(k: 9)` passes `9` right after `self`, but the interpreter expects `k`
/// in the local after `a`. The JIT entry, the inliner, and the function stub all need that
/// mapping, so they get it from here rather than each working it out.
pub struct ArgumentLayout {
    num_locals: usize,
    param_size: usize,
    omitted: Range<usize>,
    block_local: Option<usize>,
}

impl ArgumentLayout {
    /// Describes a direct call to `iseq` that passes `passed_opt_num` of its optional parameters.
    pub fn new(iseq: IseqPtr, passed_opt_num: usize) -> Self {
        let params = unsafe { iseq.params() };
        let lead = usize::try_from(params.lead_num).unwrap();
        let optional = usize::try_from(params.opt_num).unwrap();
        assert!(passed_opt_num <= optional, "invalid optional entry for callee");
        let omitted = lead + passed_opt_num..lead + optional;
        let param_size = params.size.to_usize();
        let num_locals = unsafe { get_iseq_body_local_table_size(iseq) }.to_usize();
        assert!(omitted.end <= param_size && param_size <= num_locals, "parameters don't fit in {num_locals} locals");

        let block_local = params.flags.has_block().then(|| usize::try_from(params.block_start).unwrap());
        Self { num_locals, param_size, omitted, block_local }
    }

    /// Returns the size of the callee's local table.
    pub fn num_locals(&self) -> usize {
        self.num_locals
    }

    /// Returns the native argument count of a direct call, including `self` and the block handler.
    pub fn native_arg_count(&self) -> usize {
        1 + self.param_size - self.omitted.len()
    }

    /// Returns the packed argument that initializes `local`, if any. Packed arguments omit `self`
    /// and the block handler, so their indexes differ from native argument indexes.
    pub fn packed_arg<T: Copy>(&self, local: usize, args: &[T]) -> Option<T> {
        if Some(local) == self.block_local {
            return None;
        }
        // The packed arguments are the native ones after `self`, which is native argument zero.
        self.native_arg_index(local).map(|idx| args[idx - 1])
    }

    /// Returns which native argument initializes an interpreter local, or `None` if the call
    /// doesn't pass one for it. Native argument zero is `self`.
    pub fn native_arg_index(&self, local: usize) -> Option<usize> {
        assert!(local < self.num_locals, "local {local} is outside the {} locals", self.num_locals);
        if local >= self.param_size || self.omitted.contains(&local) {
            return None;
        }
        let skipped_opts = if local >= self.omitted.end { self.omitted.len() } else { 0 };
        Some(1 + local - skipped_opts)
    }

    /// Pairs each native argument the stub spills with its slot in the callee's frame.
    /// An omitted optional has a local slot but no native argument.
    pub fn spills(&self) -> impl Iterator<Item = (usize, BPSlot)> + '_ {
        (0..self.omitted.start).chain(self.omitted.end..self.param_size).map(|local| {
            let arg = self.native_arg_index(local).expect("every parameter outside the omitted optionals is passed");
            (arg, local_idx_to_bp_slot(self.num_locals, local))
        })
    }

    /// Returns whether the callee has a block parameter. If so, it takes the last native argument.
    pub fn has_block_param(&self) -> bool {
        self.block_local.is_some()
    }

    /// Returns the optional parameters the caller omitted, as a range of local table indexes.
    pub fn omitted_optionals(&self) -> Range<usize> {
        self.omitted.clone()
    }

    /// Returns the locals that aren't parameters, as a range of local table indexes.
    pub fn extra_locals(&self) -> Range<usize> {
        self.param_size..self.num_locals
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cruby::{eval, get_method_iseq};

    #[test]
    #[should_panic(expected = "outside")]
    fn local_past_end_cannot_address_me_cref() {
        local_idx_to_bp_slot(2, 2);
    }

    #[test]
    #[should_panic(expected = "EP offset does not address a local")]
    fn bytecode_local_cannot_address_env_data() {
        LocalEPOffset::from_operand(VALUE(VM_ENV_DATA_SIZE.to_usize() - 1));
    }

    #[test]
    #[should_panic(expected = "EP offset is below the local table")]
    fn bytecode_local_must_fit_its_iseq() {
        eval("def zjit_local_offset_target(a); end");
        let iseq = get_method_iseq("self", "zjit_local_offset_target");
        let offset = LocalEPOffset::from_operand(VALUE(VM_ENV_DATA_SIZE.to_usize() + 1));
        offset.to_local_idx(iseq);
    }

    #[test]
    fn test_argument_layout_for_optional_keyword_and_block() {
        eval("def zjit_argument_layout_target(a, b = 1, *r, c, k:, &blk); _extra = a; end");
        let iseq = get_method_iseq("self", "zjit_argument_layout_target");

        // The locals are [a, b, r, c, k, kw_bits, blk, _extra], followed by three environment
        // slots. Omitting b leaves its slot at BP-10 empty without skipping a native argument.
        let omitted = ArgumentLayout::new(iseq, 0);
        let slots = [-11, -9, -8, -7, -6, -5].map(BPSlot);
        assert!(omitted.spills().eq((1..).zip(slots)));

        let filled = ArgumentLayout::new(iseq, 1);
        let slots = [-11, -10, -9, -8, -7, -6, -5].map(BPSlot);
        assert!(filled.spills().eq((1..).zip(slots)));
    }
}
