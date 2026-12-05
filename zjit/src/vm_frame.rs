//! Typed views of the interpreter's frame layout.
//!
//! JIT code shares its frames with the interpreter, so it reads and writes the same
//! `rb_control_frame_t` fields, environment slots, and VM stack slots that `vm_push_frame()`
//! lays out. Getting one of those offsets wrong corrupts the frame, so this module is the one
//! place that turns those locations into byte displacements. Callers name the slot they mean
//! instead of repeating the pointer arithmetic. The control frame offsets and environment
//! indexes come from the bindgen definitions rather than from hand-copied numbers.
//!
//! Everything here runs while compiling and only builds operands, so it adds nothing to the
//! generated code.
//!
//! A frame on the VM stack, as an array of `VALUE` with addresses growing to the right:
//!
//! ```text
//!   |<------- locals ------->|<---- VM_ENV_DATA_SIZE --->|<-- operand stack -->
//!   +---------+-----+--------+---------+---------+-------+---------+-----+
//!   | local 0 | ... | local n| me/cref | specval | flags | stack 0 | ... |
//!   +---------+-----+--------+---------+---------+-------+---------+-----+
//!                                                ^       ^
//!                                                EP      BP
//! ```
//!
//! EP (`cfp->ep`) points at the flags slot. BP is the base of the operand stack, which is the
//! value of `cfp->sp` when the frame is pushed. The interpreter moves `cfp->sp` as it pushes and
//! pops values, but ZJIT keeps the running frame's BP in the SP register instead, so SP-relative
//! slots are also BP-relative. The SP register only changes when JIT code switches to a callee's
//! frame and when it switches back.

use std::mem::{offset_of, size_of};

use crate::backend::lir::{CFP, Opnd, SP};
use crate::cruby::{
    SIZEOF_VALUE_I32, VALUE_BITS, VM_ENV_DATA_INDEX_FLAGS, VM_ENV_DATA_INDEX_ME_CREF, VM_ENV_DATA_INDEX_SPECVAL,
    rb_control_frame_t,
};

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
    /// Returns the field's index relative to EP.
    fn index(self) -> i32 {
        match self {
            Self::MeCref => VM_ENV_DATA_INDEX_ME_CREF,
            Self::Specval => VM_ENV_DATA_INDEX_SPECVAL,
            Self::Flags => i32::try_from(VM_ENV_DATA_INDEX_FLAGS).unwrap(),
        }
    }

    /// Returns the field's byte displacement from EP.
    pub fn disp(self) -> i32 {
        slot_disp(self.index())
    }
}

/// The number of slots from a frame's EP up to its BP, for as long as the frame's environment
/// is on the stack. `vm_push_frame()` sets `cfp->ep` to `sp - 1`, so BP is the slot right after
/// EP. This converts between EP-relative and BP-relative slot indexes.
const EP_TO_BP_SLOTS: i32 = 1;

/// Returns the byte displacement from EP of the local variable that's `ep_offset` slots below EP.
pub const fn ep_local_disp(ep_offset: i32) -> i32 {
    slot_disp(-ep_offset)
}

/// Returns the byte displacement from BP of the local variable that's `ep_offset` slots below
/// EP. This only finds the local while the frame's environment is still on the VM stack. Once
/// the environment has escaped to the heap, the local has to be reached through EP instead.
pub const fn bp_local_disp(ep_offset: i32) -> i32 {
    slot_disp(-(ep_offset + EP_TO_BP_SLOTS))
}

/// Converts a struct size or field offset into a displacement. `try_from` isn't usable in a
/// `const fn`, so this checks the range by hand before narrowing.
const fn struct_disp(bytes: usize) -> i32 {
    assert!(bytes <= i32::MAX as usize);
    bytes as i32
}

/// Returns the VM stack slot `idx` VALUEs above the SP register as a memory operand. Slot 0 is the
/// bottom of the current frame's operand stack, and negative indexes reach into its environment.
///
/// Pass the result to `lea` when you want the address of the slot rather than its contents.
pub fn sp_slot(idx: impl TryInto<i32>) -> Opnd {
    let idx = idx.try_into().unwrap_or_else(|_| panic!("VM stack slot index does not fit in i32"));
    Opnd::mem(VALUE_BITS, SP, slot_disp(idx))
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

    /// Returns the operand for the local variable that's `ep_offset` slots below EP.
    pub fn local(self, ep_offset: i32) -> Opnd {
        Opnd::mem(VALUE_BITS, self.0, ep_local_disp(ep_offset))
    }
}
