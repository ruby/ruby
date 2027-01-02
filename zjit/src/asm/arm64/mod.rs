#![allow(dead_code)] // For instructions and operands we're not currently using.
#![allow(clippy::upper_case_acronyms)]
#![allow(clippy::identity_op)]
#![allow(clippy::self_named_constructors)]
#![allow(clippy::unusual_byte_groupings)]

use crate::asm::CodeBlock;

mod arg;
mod inst;
mod opnd;

use inst::*;

// We're going to make these public to make using these things easier in the
// backend (so they don't have to have knowledge about the submodule).
pub use arg::*;
pub use opnd::*;

/// The extend type for register operands in extended register instructions.
/// It's the result size is determined by the destination register and
/// the source size interpreted using the last letter.
#[derive(Clone, Copy)]
pub enum ExtendType {
    UXTB = 0b000, // unsigned extend byte
    UXTH = 0b001, // unsigned extend halfword
    UXTW = 0b010, // unsigned extend word
    UXTX = 0b011, // unsigned extend doubleword
    SXTB = 0b100, // signed extend byte
    SXTH = 0b101, // signed extend halfword
    SXTW = 0b110, // signed extend word
    SXTX = 0b111, // signed extend doubleword
}

/// Checks that a signed value fits within the specified number of bits.
pub const fn imm_fits_bits(imm: i64, num_bits: u8) -> bool {
    let minimum = if num_bits == 64 { i64::MIN } else { -(2_i64.pow((num_bits as u32) - 1)) };
    let maximum = if num_bits == 64 { i64::MAX } else { 2_i64.pow((num_bits as u32) - 1) - 1 };

    imm >= minimum && imm <= maximum
}

/// Checks that an unsigned value fits within the specified number of bits.
pub const fn uimm_fits_bits(uimm: u64, num_bits: u8) -> bool {
    let maximum = if num_bits == 64 { u64::MAX } else { 2_u64.pow(num_bits as u32) - 1 };

    uimm <= maximum
}

/// ADD - add rn and rm, put the result in rd, don't update flags
pub fn add(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            DataReg::add(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(uimm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            DataImm::add(rd.reg_no, rn.reg_no, uimm12.try_into().unwrap(), rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Imm(imm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            if imm12 < 0 {
                DataImm::sub(rd.reg_no, rn.reg_no, (-imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            } else {
                DataImm::add(rd.reg_no, rn.reg_no, (imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            }
        },
        _ => panic!("Invalid operand combination to add instruction."),
    };

    cb.write_bytes(&bytes);
}

/// Encode ADD (extended register)
///
/// <https://developer.arm.com/documentation/ddi0602/2023-09/Base-Instructions/ADD--extended-register---Add--extended-register-->
///
///   31 30 29 28 27 26 25 24 23 22 21 20 19 18 17 16 15 14 13 12  11 10 09 08 07 06 05 04 03 02 01 00
///             0  1  0  1  1  0  0  1  │           │ │      │  │      │  │           │  │           │
///   sf op  S                          └────rm─────┘ └option┘  └─imm3─┘  └────rn─────┘  └────rd─────┘
fn encode_add_extend(rd: u8, rn: u8, rm: u8, extend_type: ExtendType, shift: u8, num_bits: u8) -> [u8; 4] {
    assert!(shift <= 4, "shift must be 0-4");

    ((Sf::from(num_bits) as u32) << 31 |
     0b0 << 30 |        // op = 0 for add
     0b0 << 29 |        // S = 0 for non-flag-setting
     0b01011001 << 21 |
     (rm as u32) << 16 |
     (extend_type as u32) << 13 |
     (shift as u32) << 10 |
     (rn as u32) << 5 |
     rd as u32).to_le_bytes()
}

/// ADD (extended register) - add rn and rm with UXTX extension (no extension for 64-bit registers)
/// This is equivalent to a regular ADD for 64-bit registers since UXTX with shift 0 means no modification.
/// For reg_no=31, rd and rn mean SP while with rm means the zero register.
pub fn add_extended(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            encode_add_extend(rd.reg_no, rn.reg_no, rm.reg_no, ExtendType::UXTX, 0, rd.num_bits)
        },
        _ => panic!("Invalid operand combination to add_extend instruction."),
    };

    cb.write_bytes(&bytes);
}

/// ADDS - add rn and rm, put the result in rd, update flags
pub fn adds(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            DataReg::adds(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(imm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            DataImm::adds(rd.reg_no, rn.reg_no, imm12.try_into().unwrap(), rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Imm(imm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            if imm12 < 0 {
                DataImm::subs(rd.reg_no, rn.reg_no, (-imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            } else {
                DataImm::adds(rd.reg_no, rn.reg_no, (imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            }
        },
        _ => panic!("Invalid operand combination to adds instruction."),
    };

    cb.write_bytes(&bytes);
}

/// ADR - form a PC-relative address and load it into a register
pub fn adr(cb: &mut CodeBlock, rd: A64Opnd, imm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, imm) {
        (A64Opnd::Reg(rd), A64Opnd::Imm(imm)) => {
            assert!(rd.num_bits == 64, "The destination register must be 64 bits.");
            assert!(imm_fits_bits(imm, 21), "The immediate operand must be 21 bits or less.");

            PCRelative::adr(rd.reg_no, imm as i32).into()
        },
        _ => panic!("Invalid operand combination to adr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// ADRP - form a PC-relative address to a 4KB page and load it into a register.
/// This is effectively the same as ADR except that the immediate must be a
/// multiple of 4KB.
pub fn adrp(cb: &mut CodeBlock, rd: A64Opnd, imm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, imm) {
        (A64Opnd::Reg(rd), A64Opnd::Imm(imm)) => {
            assert!(rd.num_bits == 64, "The destination register must be 64 bits.");
            assert!(imm_fits_bits(imm, 32), "The immediate operand must be 32 bits or less.");

            PCRelative::adrp(rd.reg_no, imm as i32).into()
        },
        _ => panic!("Invalid operand combination to adr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// AND - and rn and rm, put the result in rd, don't update flags
pub fn and(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            LogicalReg::and(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(imm)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            let bitmask_imm = if rd.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::and(rd.reg_no, rn.reg_no, bitmask_imm, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to and instruction."),
    };

    cb.write_bytes(&bytes);
}

/// ANDS - and rn and rm, put the result in rd, update flags
pub fn ands(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            LogicalReg::ands(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(imm)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            let bitmask_imm = if rd.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::ands(rd.reg_no, rn.reg_no, bitmask_imm, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ands instruction."),
    };

    cb.write_bytes(&bytes);
}

/// ASR - arithmetic shift right rn by shift, put the result in rd, don't update
/// flags
pub fn asr(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, shift: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, shift) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(shift)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            assert!(uimm_fits_bits(shift, 6), "The shift operand must be 6 bits or less.");

            SBFM::asr(rd.reg_no, rn.reg_no, shift.try_into().unwrap(), rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to asr instruction: asr {rd:?}, {rn:?}, {shift:?}"),
    };

    cb.write_bytes(&bytes);
}

/// Whether or not the offset between two instructions fits into the branch with
/// or without link instruction. If it doesn't, then we have to load the value
/// into a register first.
pub const fn b_offset_fits_bits(offset: i64) -> bool {
    imm_fits_bits(offset, 26)
}

/// B - branch without link (offset is number of instructions to jump)
pub fn b(cb: &mut CodeBlock, offset: InstructionOffset) {
    assert!(b_offset_fits_bits(offset.into()), "The immediate operand must be 26 bits or less.");
    let bytes: [u8; 4] = Call::b(offset).into();

    cb.write_bytes(&bytes);
}

/// Whether or not the offset in number of instructions between two instructions
/// fits into the b.cond instruction. If it doesn't, then we have to load the
/// value into a register first, then use the b.cond instruction to skip past a
/// direct jump.
pub const fn bcond_offset_fits_bits(offset: i64) -> bool {
    imm_fits_bits(offset, 19)
}

/// B.cond - branch to target if condition is true
pub fn bcond(cb: &mut CodeBlock, cond: u8, offset: InstructionOffset) {
    _ = Condition;
    assert!(bcond_offset_fits_bits(offset.into()), "The offset must be 19 bits or less.");
    let bytes: [u8; 4] = BranchCond::bcond(cond, offset).into();

    cb.write_bytes(&bytes);
}

/// BL - branch with link (offset is number of instructions to jump)
pub fn bl(cb: &mut CodeBlock, offset: InstructionOffset) {
    assert!(b_offset_fits_bits(offset.into()), "The offset must be 26 bits or less.");
    let bytes: [u8; 4] = Call::bl(offset).into();

    cb.write_bytes(&bytes);
}

/// BLR - branch with link to a register
pub fn blr(cb: &mut CodeBlock, rn: A64Opnd) {
    let bytes: [u8; 4] = match rn {
        A64Opnd::Reg(rn) => Branch::blr(rn.reg_no).into(),
        _ => panic!("Invalid operand to blr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// BR - branch to a register
pub fn br(cb: &mut CodeBlock, rn: A64Opnd) {
    let bytes: [u8; 4] = match rn {
        A64Opnd::Reg(rn) => Branch::br(rn.reg_no).into(),
        _ => panic!("Invalid operand to br instruction."),
    };

    cb.write_bytes(&bytes);
}

/// BRK - create a breakpoint
pub fn brk(cb: &mut CodeBlock, imm16: A64Opnd) {
    let bytes: [u8; 4] = match imm16 {
        A64Opnd::None => Breakpoint::brk(0xf000).into(),
        A64Opnd::UImm(imm16) => {
            assert!(uimm_fits_bits(imm16, 16), "The immediate operand must be 16 bits or less.");
            Breakpoint::brk(imm16 as u16).into()
        },
        _ => panic!("Invalid operand combination to brk instruction.")
    };

    cb.write_bytes(&bytes);
}

/// UDF - permanently undefined instruction
pub fn udf(cb: &mut CodeBlock, imm16: u16) {
    let bytes: [u8; 4] = Udf::udf(imm16).into();
    cb.write_bytes(&bytes);
}

/// CMP - compare rn and rm, update flags
pub fn cmp(cb: &mut CodeBlock, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rn, rm) {
        (A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            DataReg::cmp(rn.reg_no, rm.reg_no, rn.num_bits).into()
        },
        (A64Opnd::Reg(rn), A64Opnd::Imm(imm12)) => {
            DataImm::cmp(rn.reg_no, (imm12 as u64).try_into().unwrap(), rn.num_bits).into()
        },
        (A64Opnd::Reg(rn), A64Opnd::UImm(imm12)) => {
            DataImm::cmp(rn.reg_no, imm12.try_into().unwrap(), rn.num_bits).into()
        },
        _ => panic!("Invalid operand combination to cmp instruction."),
    };

    cb.write_bytes(&bytes);
}

/// CSEL - conditionally select between two registers
pub fn csel(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd, cond: u8) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            Conditional::csel(rd.reg_no, rn.reg_no, rm.reg_no, cond, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to csel instruction."),
    };

    cb.write_bytes(&bytes);
}

/// EOR - perform a bitwise XOR of rn and rm, put the result in rd, don't update flags
pub fn eor(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            LogicalReg::eor(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(imm)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            let bitmask_imm = if rd.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::eor(rd.reg_no, rn.reg_no, bitmask_imm, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to eor instruction."),
    };

    cb.write_bytes(&bytes);
}

/// STADD - atomically add rs to the value at [rn], discarding the old value, with
/// no ordering constraints (relaxed). Requires FEAT_LSE. This is an alias of
/// LDADD with the zero register as the destination.
pub fn stadd(cb: &mut CodeBlock, rs: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rs, rn) {
        (A64Opnd::Reg(rs), A64Opnd::Reg(rn)) => {
            assert!(rs.num_bits == rn.num_bits, "All operands must be of the same size.");

            Atomic::ldadd(rs.reg_no, XZR_REG.reg_no, rn.reg_no, rs.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stadd instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDADDAL - atomic add with acquire and release semantics
pub fn ldaddal(cb: &mut CodeBlock, rs: A64Opnd, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rs, rt, rn) {
        (A64Opnd::Reg(rs), A64Opnd::Reg(rt), A64Opnd::Reg(rn)) => {
            assert!(
                rs.num_bits == rt.num_bits && rt.num_bits == rn.num_bits,
                "All operands must be of the same size."
            );

            Atomic::ldaddal(rs.reg_no, rt.reg_no, rn.reg_no, rs.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldaddal instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDAXR - atomic load with acquire semantics
pub fn ldaxr(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Reg(rn)) => {
            assert_eq!(rn.num_bits, 64, "rn must be a 64-bit register.");

            LoadStoreExclusive::ldaxr(rt.reg_no, rn.reg_no, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldaxr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDP (signed offset) - load a pair of registers from memory
pub fn ldp(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");
            assert_ne!(rt1.reg_no, rt2.reg_no, "Behavior is unpredictable with pairs of the same register");

            RegisterPair::ldp(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDP (pre-index) - load a pair of registers from memory, update the base pointer before loading it
pub fn ldp_pre(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");
            assert_ne!(rt1.reg_no, rt2.reg_no, "Behavior is unpredictable with pairs of the same register");

            RegisterPair::ldp_pre(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDP (post-index) - load a pair of registers from memory, update the base pointer after loading it
pub fn ldp_post(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");
            assert_ne!(rt1.reg_no, rt2.reg_no, "Behavior is unpredictable with pairs of the same register");

            RegisterPair::ldp_post(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDR - load a memory address into a register with a register offset
pub fn ldr(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn, rm) {
        (A64Opnd::Reg(rt), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rt.num_bits == rn.num_bits, "Expected registers to be the same size");
            assert!(rn.num_bits == rm.num_bits, "Expected registers to be the same size");

            LoadRegister::ldr(rt.reg_no, rn.reg_no, rm.reg_no, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldr instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDR - load a PC-relative memory address into a register
pub fn ldr_literal(cb: &mut CodeBlock, rt: A64Opnd, rn: InstructionOffset) {
    let bytes: [u8; 4] = match rt {
        A64Opnd::Reg(rt) => {
            LoadLiteral::ldr_literal(rt.reg_no, rn, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDRH - load a halfword from memory
pub fn ldrh(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 12), "The displacement must be 12 bits or less.");

            HalfwordImm::ldrh(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldrh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDRH (pre-index) - load a halfword from memory, update the base pointer before loading it
pub fn ldrh_pre(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 9), "The displacement must be 9 bits or less.");

            HalfwordImm::ldrh_pre(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldrh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDRH (post-index) - load a halfword from memory, update the base pointer after loading it
pub fn ldrh_post(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 9), "The displacement must be 9 bits or less.");

            HalfwordImm::ldrh_post(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldrh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// Whether or not a memory address displacement fits into the maximum number of
/// bits such that it can be used without loading it into a register first.
pub fn mem_disp_fits_bits(disp: i32) -> bool {
    imm_fits_bits(disp.into(), 9)
}

/// LDR (post-index) - load a register from memory, update the base pointer after loading it
pub fn ldr_post(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "All operands must be of the same size.");
            assert!(mem_disp_fits_bits(rn.disp), "The displacement must be 9 bits or less.");

            LoadStore::ldr_post(rt.reg_no, rn.base_reg_no, rn.disp as i16, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDR (pre-index) - load a register from memory, update the base pointer before loading it
pub fn ldr_pre(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "All operands must be of the same size.");
            assert!(mem_disp_fits_bits(rn.disp), "The displacement must be 9 bits or less.");

            LoadStore::ldr_pre(rt.reg_no, rn.base_reg_no, rn.disp as i16, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to ldr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// LDUR - load a memory address into a register
pub fn ldur(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Reg(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "All operands must be of the same size.");

            LoadStore::ldur(rt.reg_no, rn.reg_no, 0, rt.num_bits).into()
        },
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "Expected registers to be the same size");
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldur(rt.reg_no, rn.base_reg_no, rn.disp as i16, rt.num_bits).into()
        },
        _ => panic!("Invalid operands for LDUR")
    };

    cb.write_bytes(&bytes);
}

/// LDURH - load a byte from memory, zero-extend it, and write it to a register
pub fn ldurh(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldurh(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operands for LDURH")
    };

    cb.write_bytes(&bytes);
}

/// LDURB - load a byte from memory, zero-extend it, and write it to a register
pub fn ldurb(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "Expected registers to be the same size");
            assert!(rt.num_bits == 8, "Expected registers to have size 8");
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldurb(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operands for LDURB")
    };

    cb.write_bytes(&bytes);
}

/// LDURSB - load a byte from memory, sign-extend it, and write it to a register
pub fn ldursb(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rn.num_bits, 8, "Expected the memory operand to be 8 bits");
            assert_eq!(rt.num_bits, 64, "Expected the destination register to be 64 bits");
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldursb(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldursb instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDURSH - load a halfword from memory, sign-extend it, and write it to a register
pub fn ldursh(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rn.num_bits, 16, "Expected the memory operand to be 16 bits");
            assert_eq!(rt.num_bits, 64, "Expected the destination register to be 64 bits");
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldursh(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldursh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LDURSW - load a 32-bit memory address into a register and sign-extend it
pub fn ldursw(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rn.num_bits, 32, "Expected the memory operand to be 32 bits");
            assert_eq!(rt.num_bits, 64, "Expected the destination register to be 64 bits");
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::ldursw(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to ldursw instruction.")
    };

    cb.write_bytes(&bytes);
}

/// LSL - logical shift left a register by an immediate
pub fn lsl(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, shift: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, shift) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(uimm)) => {
            assert!(rd.num_bits == rn.num_bits, "Expected registers to be the same size");
            assert!(uimm_fits_bits(uimm, 6), "Expected shift to be 6 bits or less");

            ShiftImm::lsl(rd.reg_no, rn.reg_no, uimm as u8, rd.num_bits).into()
        },
        _ => panic!("Invalid operands combination {rd:?} {rn:?} {shift:?} to lsl instruction")
    };

    cb.write_bytes(&bytes);
}

/// LSR - logical shift right a register by an immediate
pub fn lsr(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, shift: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, shift) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(uimm)) => {
            assert!(rd.num_bits == rn.num_bits, "Expected registers to be the same size");
            assert!(uimm_fits_bits(uimm, 6), "Expected shift to be 6 bits or less");

            ShiftImm::lsr(rd.reg_no, rn.reg_no, uimm as u8, rd.num_bits).into()
        },
        _ => panic!("Invalid operands combination to lsr instruction")
    };

    cb.write_bytes(&bytes);
}

/// MOV - move a value in a register to another register
pub fn mov(cb: &mut CodeBlock, rd: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rm) {
        (A64Opnd::Reg(A64Reg { reg_no: 31, num_bits: 64, .. }), A64Opnd::Reg(rm)) => {
            assert!(rm.num_bits == 64, "Expected rm to be 64 bits");

            DataImm::add(31, rm.reg_no, 0.try_into().unwrap(), 64).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(A64Reg { reg_no: 31, num_bits: 64, .. })) => {
            assert!(rd.num_bits == 64, "Expected rd to be 64 bits");

            DataImm::add(rd.reg_no, 31, 0.try_into().unwrap(), 64).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rm.num_bits, "Expected registers to be the same size");

            LogicalReg::mov(rd.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::UImm(0)) => {
            LogicalReg::mov(rd.reg_no, XZR_REG.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::UImm(imm)) => {
            let bitmask_imm = if rd.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::mov(rd.reg_no, bitmask_imm, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to mov instruction: {rd:?}, {rm:?}")
    };

    cb.write_bytes(&bytes);
}

/// MOVK - move a 16 bit immediate into a register, keep the other bits in place
pub fn movk(cb: &mut CodeBlock, rd: A64Opnd, imm16: A64Opnd, shift: u8) {
    let bytes: [u8; 4] = match (rd, imm16) {
        (A64Opnd::Reg(rd), A64Opnd::UImm(imm16)) => {
            assert!(uimm_fits_bits(imm16, 16), "The immediate operand must be 16 bits or less.");

            Mov::movk(rd.reg_no, imm16 as u16, shift, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to movk instruction.")
    };

    cb.write_bytes(&bytes);
}

/// MOVN - load a register with the complement of a shifted then zero extended 16-bit immediate
/// <https://developer.arm.com/documentation/ddi0602/2025-06/Base-Instructions/MOVN--Move-wide-with-NOT->
pub fn movn(cb: &mut CodeBlock, rd: A64Opnd, imm16: A64Opnd, shift: u8) {
    let bytes: [u8; 4] = match (rd, imm16) {
        (A64Opnd::Reg(rd), A64Opnd::UImm(imm16)) => {
            assert!(uimm_fits_bits(imm16, 16), "The immediate operand must be 16 bits or less.");

            Mov::movn(rd.reg_no, imm16 as u16, shift, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to movn instruction.")
    };

    cb.write_bytes(&bytes);
}

/// MOVZ - move a 16 bit immediate into a register, zero the other bits
pub fn movz(cb: &mut CodeBlock, rd: A64Opnd, imm16: A64Opnd, shift: u8) {
    let bytes: [u8; 4] = match (rd, imm16) {
        (A64Opnd::Reg(rd), A64Opnd::UImm(imm16)) => {
            assert!(uimm_fits_bits(imm16, 16), "The immediate operand must be 16 bits or less.");

            Mov::movz(rd.reg_no, imm16 as u16, shift, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to movz instruction.")
    };

    cb.write_bytes(&bytes);
}

/// MRS - move a system register into a general-purpose register
pub fn mrs(cb: &mut CodeBlock, rt: A64Opnd, systemregister: SystemRegister) {
    let bytes: [u8; 4] = match rt {
        A64Opnd::Reg(rt) => {
            SysReg::mrs(rt.reg_no, systemregister).into()
        },
        _ => panic!("Invalid operand combination to mrs instruction")
    };

    cb.write_bytes(&bytes);
}

/// MSR - move a general-purpose register into a system register
pub fn msr(cb: &mut CodeBlock, systemregister: SystemRegister, rt: A64Opnd) {
    let bytes: [u8; 4] = match rt {
        A64Opnd::Reg(rt) => {
            SysReg::msr(systemregister, rt.reg_no).into()
        },
        _ => panic!("Invalid operand combination to msr instruction")
    };

    cb.write_bytes(&bytes);
}

/// MUL - multiply two registers, put the result in a third register
pub fn mul(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits, "Expected registers to be the same size");

            MAdd::mul(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to mul instruction")
    };

    cb.write_bytes(&bytes);
}

/// SMULH - multiply two 64-bit registers to produce a 128-bit result, put the high 64-bits of the result into rd
pub fn smulh(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits, "Expected registers to be the same size");
            assert!(rd.num_bits == 64, "smulh only applicable to 64-bit registers");

            SMulH::smulh(rd.reg_no, rn.reg_no, rm.reg_no).into()
        },
        _ => panic!("Invalid operand combination to mul instruction")
    };

    cb.write_bytes(&bytes);
}

/// MVN - move a value in a register to another register, negating it
pub fn mvn(cb: &mut CodeBlock, rd: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rm.num_bits, "Expected registers to be the same size");

            LogicalReg::mvn(rd.reg_no, rm.reg_no, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to mvn instruction")
    };

    cb.write_bytes(&bytes);
}

/// NOP - no-operation, used for alignment purposes
pub fn nop(cb: &mut CodeBlock) {
    let bytes: [u8; 4] = Nop::nop().into();

    cb.write_bytes(&bytes);
}

/// ORN - perform a bitwise OR of rn and NOT rm, put the result in rd, don't update flags
pub fn orn(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits, "Expected registers to be the same size");

            LogicalReg::orn(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to orn instruction.")
    };

    cb.write_bytes(&bytes);
}

/// ORR - perform a bitwise OR of rn and rm, put the result in rd, don't update flags
pub fn orr(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            LogicalReg::orr(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(imm)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");
            let bitmask_imm = if rd.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::orr(rd.reg_no, rn.reg_no, bitmask_imm, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to orr instruction."),
    };

    cb.write_bytes(&bytes);
}

/// STLXR - store a value to memory, release exclusive access
pub fn stlxr(cb: &mut CodeBlock, rs: A64Opnd, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rs, rt, rn) {
        (A64Opnd::Reg(rs), A64Opnd::Reg(rt), A64Opnd::Reg(rn)) => {
            assert_eq!(rs.num_bits, 32, "rs must be a 32-bit register.");
            assert_eq!(rn.num_bits, 64, "rn must be a 64-bit register.");

            LoadStoreExclusive::stlxr(rs.reg_no, rt.reg_no, rn.reg_no, rn.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stlxr instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STP (signed offset) - store a pair of registers to memory
///
/// Unlike LDP, STP with the same source register twice is well-defined
/// (e.g. `stp xzr, xzr` is a common way to zero 16 bytes), so the pair is
/// not asserted to be distinct.
pub fn stp(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");

            RegisterPair::stp(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STP (pre-index) - store a pair of registers to memory, update the base pointer before loading it
///
/// Unlike LDP, STP with the same source register twice is well-defined; see [stp].
pub fn stp_pre(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");
            assert!( !(rn.base_reg_no != 31 && (rn.base_reg_no == rt1.reg_no || rn.base_reg_no == rt2.reg_no)),
                "Behavior is unpredictable when storing and writing back to the same register ({})", rn.base_reg_no);

            RegisterPair::stp_pre(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STP (post-index) - store a pair of registers to memory, update the base pointer after loading it
///
/// Unlike LDP, STP with the same source register twice is well-defined; see [stp].
pub fn stp_post(cb: &mut CodeBlock, rt1: A64Opnd, rt2: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt1, rt2, rn) {
        (A64Opnd::Reg(rt1), A64Opnd::Reg(rt2), A64Opnd::Mem(rn)) => {
            assert!(rt1.num_bits == rt2.num_bits, "Expected source registers to be the same size");
            assert!(imm_fits_bits(rn.disp.into(), 10), "The displacement must be 10 bits or less.");
            assert!( !(rn.base_reg_no != 31 && (rn.base_reg_no == rt1.reg_no || rn.base_reg_no == rt2.reg_no)),
                "Behavior is unpredictable when storing and writing back to the same register ({})", rn.base_reg_no);

            RegisterPair::stp_post(rt1.reg_no, rt2.reg_no, rn.base_reg_no, rn.disp as i16, rt1.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stp instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STR (post-index) - store a register to memory, update the base pointer after loading it
pub fn str_post(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "All operands must be of the same size.");
            assert!(mem_disp_fits_bits(rn.disp), "The displacement must be 9 bits or less.");

            LoadStore::str_post(rt.reg_no, rn.base_reg_no, rn.disp as i16, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to str instruction."),
    };

    cb.write_bytes(&bytes);
}

/// STR (pre-index) - store a register to memory, update the base pointer before loading it
pub fn str_pre(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rt.num_bits == rn.num_bits, "All operands must be of the same size.");
            assert!(mem_disp_fits_bits(rn.disp), "The displacement must be 9 bits or less.");

            LoadStore::str_pre(rt.reg_no, rn.base_reg_no, rn.disp as i16, rt.num_bits).into()
        },
        _ => panic!("Invalid operand combination to str instruction."),
    };

    cb.write_bytes(&bytes);
}

/// STRH - store a halfword into memory
pub fn strh(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 12), "The displacement must be 12 bits or less.");

            HalfwordImm::strh(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to strh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STRH (pre-index) - store a halfword into memory, update the base pointer before loading it
pub fn strh_pre(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 9), "The displacement must be 9 bits or less.");

            HalfwordImm::strh_pre(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to strh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STRH (post-index) - store a halfword into memory, update the base pointer after loading it
pub fn strh_post(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert_eq!(rt.num_bits, 32, "Expected to be loading a halfword");
            assert!(imm_fits_bits(rn.disp.into(), 9), "The displacement must be 9 bits or less.");

            HalfwordImm::strh_post(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to strh instruction.")
    };

    cb.write_bytes(&bytes);
}

/// STUR - store a value in a register at a memory address
pub fn stur(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rn.num_bits == 32 || rn.num_bits == 64);
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement {} to be 9 bits or less", rn.disp);

            LoadStore::stur(rt.reg_no, rn.base_reg_no, rn.disp as i16, rn.num_bits).into()
        },
        _ => panic!("Invalid operand combination to stur instruction: {rt:?}, {rn:?}")
    };

    cb.write_bytes(&bytes);
}

/// STURH - store a value in a register at a memory address
pub fn sturh(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rn.num_bits == 16);
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement to be 9 bits or less");

            LoadStore::sturh(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to sturh instruction: {rt:?}, {rn:?}")
    };

    cb.write_bytes(&bytes);
}

pub fn sturb(cb: &mut CodeBlock, rt: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rt, rn) {
        (A64Opnd::Reg(rt), A64Opnd::Mem(rn)) => {
            assert!(rn.num_bits == 8);
            assert!(mem_disp_fits_bits(rn.disp), "Expected displacement {} to be 9 bits or less", rn.disp);

            LoadStore::sturb(rt.reg_no, rn.base_reg_no, rn.disp as i16).into()
        },
        _ => panic!("Invalid operand combination to sturb instruction: {rt:?}, {rn:?}")
    };

    cb.write_bytes(&bytes);
}

/// SUB - subtract rm from rn, put the result in rd, don't update flags
pub fn sub(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            DataReg::sub(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(uimm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            DataImm::sub(rd.reg_no, rn.reg_no, uimm12.try_into().unwrap(), rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Imm(imm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            if imm12 < 0 {
                DataImm::add(rd.reg_no, rn.reg_no, (-imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            } else {
                DataImm::sub(rd.reg_no, rn.reg_no, (imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            }
        },
        _ => panic!("Invalid operand combination to sub instruction."),
    };

    cb.write_bytes(&bytes);
}

/// SUBS - subtract rm from rn, put the result in rd, update flags
pub fn subs(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn, rm) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(
                rd.num_bits == rn.num_bits && rn.num_bits == rm.num_bits,
                "All operands must be of the same size."
            );

            DataReg::subs(rd.reg_no, rn.reg_no, rm.reg_no, rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::UImm(uimm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            DataImm::subs(rd.reg_no, rn.reg_no, uimm12.try_into().unwrap(), rd.num_bits).into()
        },
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn), A64Opnd::Imm(imm12)) => {
            assert!(rd.num_bits == rn.num_bits, "rd and rn must be of the same size.");

            if imm12 < 0 {
                DataImm::adds(rd.reg_no, rn.reg_no, (-imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            } else {
                DataImm::subs(rd.reg_no, rn.reg_no, (imm12 as u64).try_into().unwrap(), rd.num_bits).into()
            }
        },
        _ => panic!("Invalid operand combination to subs instruction."),
    };

    cb.write_bytes(&bytes);
}

/// SXTH - sign extend the lowest halfword of a register into a register
pub fn sxth(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn)) => {
            assert_eq!(rd.num_bits, 64, "rd must be 64-bits wide.");
            assert_eq!(rn.num_bits, 32, "rn must be 32-bits wide.");

            SBFM::sxth(rd.reg_no, rn.reg_no).into()
        },
        _ => panic!("Invalid operand combination to sxth instruction."),
    };

    cb.write_bytes(&bytes);
}

/// SXTW - sign extend a 32-bit register into a 64-bit register
pub fn sxtw(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn)) => {
            assert_eq!(rd.num_bits, 64, "rd must be 64-bits wide.");
            assert_eq!(rn.num_bits, 32, "rn must be 32-bits wide.");

            SBFM::sxtw(rd.reg_no, rn.reg_no).into()
        },
        _ => panic!("Invalid operand combination to sxtw instruction."),
    };

    cb.write_bytes(&bytes);
}

/// REV - reverse the bytes of a register
pub fn rev(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn)) => {
            assert!(rd.num_bits == rn.num_bits, "Expected registers to be the same size");

            Rev::rev(rd.reg_no, rn.reg_no, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to rev instruction")
    };

    cb.write_bytes(&bytes);
}

/// REV16 - reverse the bytes within each halfword of a register
pub fn rev16(cb: &mut CodeBlock, rd: A64Opnd, rn: A64Opnd) {
    let bytes: [u8; 4] = match (rd, rn) {
        (A64Opnd::Reg(rd), A64Opnd::Reg(rn)) => {
            assert!(rd.num_bits == rn.num_bits, "Expected registers to be the same size");

            Rev::rev16(rd.reg_no, rn.reg_no, rd.num_bits).into()
        },
        _ => panic!("Invalid operand combination to rev16 instruction")
    };

    cb.write_bytes(&bytes);
}

/// RET - unconditionally return to a location in a register, defaults to X30
pub fn ret(cb: &mut CodeBlock, rn: A64Opnd) {
    let bytes: [u8; 4] = match rn {
        A64Opnd::None => Branch::ret(30).into(),
        A64Opnd::Reg(reg) => Branch::ret(reg.reg_no).into(),
        _ => panic!("Invalid operand to ret instruction.")
    };

    cb.write_bytes(&bytes);
}

/// TBNZ - test bit and branch if not zero
pub fn tbnz(cb: &mut CodeBlock, rt: A64Opnd, bit_num: A64Opnd, offset: A64Opnd) {
    let bytes: [u8; 4] = match (rt, bit_num, offset) {
        (A64Opnd::Reg(rt), A64Opnd::UImm(bit_num), A64Opnd::Imm(offset)) => {
            TestBit::tbnz(rt.reg_no, bit_num.try_into().unwrap(), offset.try_into().unwrap()).into()
        },
        _ => panic!("Invalid operand combination to tbnz instruction.")
    };

    cb.write_bytes(&bytes);
}

/// TBZ - test bit and branch if zero
pub fn tbz(cb: &mut CodeBlock, rt: A64Opnd, bit_num: A64Opnd, offset: A64Opnd) {
    let bytes: [u8; 4] = match (rt, bit_num, offset) {
        (A64Opnd::Reg(rt), A64Opnd::UImm(bit_num), A64Opnd::Imm(offset)) => {
            TestBit::tbz(rt.reg_no, bit_num.try_into().unwrap(), offset.try_into().unwrap()).into()
        },
        _ => panic!("Invalid operand combination to tbz instruction.")
    };

    cb.write_bytes(&bytes);
}

/// TST - test the bits of a register against a mask, then update flags
pub fn tst(cb: &mut CodeBlock, rn: A64Opnd, rm: A64Opnd) {
    let bytes: [u8; 4] = match (rn, rm) {
        (A64Opnd::Reg(rn), A64Opnd::Reg(rm)) => {
            assert!(rn.num_bits == rm.num_bits, "All operands must be of the same size.");

            LogicalReg::tst(rn.reg_no, rm.reg_no, rn.num_bits).into()
        },
        (A64Opnd::Reg(rn), A64Opnd::UImm(imm)) => {
            let bitmask_imm = if rn.num_bits == 32 {
                BitmaskImmediate::new_32b_reg(imm.try_into().unwrap())
            } else {
                imm.try_into()
            }.unwrap();

            LogicalImm::tst(rn.reg_no, bitmask_imm, rn.num_bits).into()
        },
        _ => panic!("Invalid operand combination to tst instruction."),
    };

    cb.write_bytes(&bytes);
}

fn assert_fp64_reg(opnd: A64Opnd) -> u8 {
    match opnd {
        A64Opnd::Reg(reg) if reg.is_fp() && reg.num_bits == 64 => {
            assert!(reg.reg_no < 32, "invalid f64 register: {reg}");
            reg.reg_no
        }
        _ => panic!("expected 64-bit FP register, got {opnd:?}"),
    }
}

fn assert_gp64_reg(opnd: A64Opnd) -> u8 {
    match opnd {
        A64Opnd::Reg(reg) if !reg.is_fp() && reg.num_bits == 64 => {
            assert!(reg.reg_no < 32, "invalid GP register: {reg}");
            reg.reg_no
        }
        _ => panic!("expected 64-bit GP register, got {opnd:?}"),
    }
}

/// Encode an IEEE 754 f64 as an AArch64 8-bit floating-point immediate if representable.
/// Covers values of the form `(-1)^s * 2^e * (1 + m/16)` with `e in -3..=4` and `m in 0..16`
/// (e.g. `±0.5`, `±1.0`, `±2.0`, `±4.0`, `±1.5`, `±3.0`).
pub fn encode_fmov_d_imm(val: f64) -> Option<u8> {
    let bits = val.to_bits();
    let frac = bits & ((1u64 << 52) - 1);
    if (frac & ((1u64 << 48) - 1)) != 0 {
        return None;
    }
    let exp = ((bits >> 52) & 0x7ff) as i32;
    if !(1020..=1027).contains(&exp) {
        return None;
    }
    let sign = ((bits >> 63) & 1) as u8;
    let b = if exp < 1024 { 1u8 } else { 0u8 };
    let cd = (exp & 0x3) as u8;
    let efgh = ((frac >> 48) & 0xf) as u8;
    Some((sign << 7) | (b << 6) | (cd << 4) | efgh)
}

/// FMOV d_dst, d_src - 64-bit FP register-to-register move
pub fn fmov_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x1e60_4000u32 | (rn << 5) | rd).to_le_bytes());
}

/// FMOV d_dst, x_src - move raw 64-bit pattern from GP register to FP register
pub fn fmov_d_from_x(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_gp64_reg(src) as u32;
    cb.write_bytes(&(0x9e67_0000u32 | (rn << 5) | rd).to_le_bytes());
}

/// FMOV x_dst, d_src - move raw 64-bit pattern from FP register to GP register
pub fn fmov_x_from_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_gp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x9e66_0000u32 | (rn << 5) | rd).to_le_bytes());
}

/// FMOV d_dst, #imm8 - materialize an 8-bit encoded f64 immediate
pub fn fmov_d_imm(cb: &mut CodeBlock, dst: A64Opnd, imm8: u8) {
    let rd = assert_fp64_reg(dst) as u32;
    cb.write_bytes(&(0x1e60_1000u32 | ((imm8 as u32) << 13) | rd).to_le_bytes());
}

/// MOVI d_dst, #0 - zero a 64-bit FP register
pub fn movi_d_zero(cb: &mut CodeBlock, dst: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    cb.write_bytes(&(0x2f00_e400u32 | rd).to_le_bytes());
}

fn emit_f64_unscaled_mem(cb: &mut CodeBlock, base: u32, fp_reg: A64Opnd, mem: A64Opnd) {
    let rt = assert_fp64_reg(fp_reg) as u32;
    let A64Opnd::Mem(mem) = mem else {
        panic!("expected memory operand, got {mem:?}");
    };
    assert!(imm_fits_bits(mem.disp as i64, 9), "expected displacement {} to fit in 9 signed bits", mem.disp);
    let imm9 = (mem.disp as u32) & 0x1ff;
    cb.write_bytes(&(base | (imm9 << 12) | ((mem.base_reg_no as u32) << 5) | rt).to_le_bytes());
}

/// LDUR d_dst, [base, #imm9]
pub fn ldur_d(cb: &mut CodeBlock, dst: A64Opnd, mem: A64Opnd) {
    emit_f64_unscaled_mem(cb, 0xfc40_0000, dst, mem);
}

/// STUR d_src, [base, #imm9]
pub fn stur_d(cb: &mut CodeBlock, src: A64Opnd, mem: A64Opnd) {
    emit_f64_unscaled_mem(cb, 0xfc00_0000, src, mem);
}

/// STP d_rt, d_rt2, [sp, #-16]! - push a pair of 64-bit FP registers onto SP
pub fn stp_d_pre(cb: &mut CodeBlock, rt: A64Opnd, rt2: A64Opnd) {
    let rt = assert_fp64_reg(rt) as u32;
    let rt2 = assert_fp64_reg(rt2) as u32;
    cb.write_bytes(&(0x6dbf_03e0u32 | (rt2 << 10) | rt).to_le_bytes());
}

/// LDP d_rt, d_rt2, [sp], #16 - pop a pair of 64-bit FP registers from SP
pub fn ldp_d_post(cb: &mut CodeBlock, rt: A64Opnd, rt2: A64Opnd) {
    let rt = assert_fp64_reg(rt) as u32;
    let rt2 = assert_fp64_reg(rt2) as u32;
    cb.write_bytes(&(0x6cc1_03e0u32 | (rt2 << 10) | rt).to_le_bytes());
}

fn emit_f64_binop_inst(cb: &mut CodeBlock, base: u32, dst: A64Opnd, left: A64Opnd, right: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_fp64_reg(left) as u32;
    let rm = assert_fp64_reg(right) as u32;
    cb.write_bytes(&(base | (rm << 16) | (rn << 5) | rd).to_le_bytes());
}

pub fn fadd_d(cb: &mut CodeBlock, dst: A64Opnd, left: A64Opnd, right: A64Opnd) { emit_f64_binop_inst(cb, 0x1e60_2800, dst, left, right); }
pub fn fsub_d(cb: &mut CodeBlock, dst: A64Opnd, left: A64Opnd, right: A64Opnd) { emit_f64_binop_inst(cb, 0x1e60_3800, dst, left, right); }
pub fn fmul_d(cb: &mut CodeBlock, dst: A64Opnd, left: A64Opnd, right: A64Opnd) { emit_f64_binop_inst(cb, 0x1e60_0800, dst, left, right); }
pub fn fdiv_d(cb: &mut CodeBlock, dst: A64Opnd, left: A64Opnd, right: A64Opnd) { emit_f64_binop_inst(cb, 0x1e60_1800, dst, left, right); }

pub fn fsqrt_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x1e61_c000u32 | (rn << 5) | rd).to_le_bytes());
}

pub fn fneg_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x1e61_4000u32 | (rn << 5) | rd).to_le_bytes());
}

pub fn fabs_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x1e60_c000u32 | (rn << 5) | rd).to_le_bytes());
}

pub fn fcmp_d(cb: &mut CodeBlock, left: A64Opnd, right: A64Opnd) {
    let rn = assert_fp64_reg(left) as u32;
    let rm = assert_fp64_reg(right) as u32;
    cb.write_bytes(&(0x1e60_2000u32 | (rm << 16) | (rn << 5)).to_le_bytes());
}

pub fn scvtf_d_from_x(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_fp64_reg(dst) as u32;
    let rn = assert_gp64_reg(src) as u32;
    cb.write_bytes(&(0x9e62_0000u32 | (rn << 5) | rd).to_le_bytes());
}

/// FCVTZS Xd, Dn - convert 64-bit float to signed 64-bit integer toward zero
pub fn fcvtzs_x_from_d(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd) {
    let rd = assert_gp64_reg(dst) as u32;
    let rn = assert_fp64_reg(src) as u32;
    cb.write_bytes(&(0x9e78_0000u32 | (rn << 5) | rd).to_le_bytes());
}

/// ROR Xd, Xn, #shift (alias for EXTR Xd, Xn, Xn, #shift)
pub fn ror(cb: &mut CodeBlock, dst: A64Opnd, src: A64Opnd, shift: u8) {
    let rd = assert_gp64_reg(dst) as u32;
    let rn = assert_gp64_reg(src) as u32;
    let imms = (shift as u32) & 63;
    cb.write_bytes(&(0x93c0_0000u32 | (rn << 16) | (imms << 10) | (rn << 5) | rd).to_le_bytes());
}

/// CBZ - branch if a register is zero
pub fn cbz(cb: &mut CodeBlock, rt: A64Opnd, offset: InstructionOffset) {
    assert!(imm_fits_bits(offset.into(), 19), "jump offset for cbz must fit in 19 bits");
    let bytes: [u8; 4] = if let A64Opnd::Reg(rt) = rt {
        cbz_cbnz(rt.num_bits, false, offset, rt.reg_no)
    } else {
        panic!("Invalid operand combination to cbz instruction.")
    };

    cb.write_bytes(&bytes);
}

/// CBNZ - branch if a register is non-zero
pub fn cbnz(cb: &mut CodeBlock, rt: A64Opnd, offset: InstructionOffset) {
    assert!(imm_fits_bits(offset.into(), 19), "jump offset for cbz must fit in 19 bits");
    let bytes: [u8; 4] = if let A64Opnd::Reg(rt) = rt {
        cbz_cbnz(rt.num_bits, true, offset, rt.reg_no)
    } else {
        panic!("Invalid operand combination to cbnz instruction.")
    };

    cb.write_bytes(&bytes);
}

/// Encode Compare and Branch on Zero (CBZ) with `op=0` or Compare and Branch on Nonzero (CBNZ)
/// with `op=1`.
///
/// <https://developer.arm.com/documentation/ddi0602/2024-03/Base-Instructions/CBZ--Compare-and-Branch-on-Zero->
///
/// +-------------+-------------+-------------+-------------+-------------+-------------+-------------+-------------+
/// | 31 30 29 28 | 27 26 25 24 | 23 22 21 20 | 19 18 17 16 | 15 14 13 12 | 11 10 09 08 | 07 06 05 04 | 03 02 01 00 |
/// | sf  0  1  1    0  1  0 op                                                                                     |
/// |                             imm19........................................................... Rt.............. |
/// +-------------+-------------+-------------+-------------+-------------+-------------+-------------+-------------+
fn cbz_cbnz(num_bits: u8, op: bool, offset: InstructionOffset, rt: u8) -> [u8; 4] {
    ((Sf::from(num_bits) as u32) << 31 |
          0b11010 << 25 |
          u32::from(op) << 24 |
          truncate_imm::<_, 19>(offset) << 5 |
          rt as u32).to_le_bytes()
}

#[cfg(test)]
mod tests {
    use super::*;
    use insta::assert_snapshot;
    use crate::assert_disasm_snapshot;

    fn compile<R>(run: R) -> CodeBlock where R: FnOnce(&mut super::CodeBlock) {
        let mut cb = super::CodeBlock::new_dummy();
        run(&mut cb);
        cb
    }

    #[test]
    fn test_imm_fits_bits() {
        assert!(imm_fits_bits(i8::MAX.into(), 8));
        assert!(imm_fits_bits(i8::MIN.into(), 8));

        assert!(imm_fits_bits(i16::MAX.into(), 16));
        assert!(imm_fits_bits(i16::MIN.into(), 16));

        assert!(imm_fits_bits(i32::MAX.into(), 32));
        assert!(imm_fits_bits(i32::MIN.into(), 32));

        assert!(imm_fits_bits(i64::MAX, 64));
        assert!(imm_fits_bits(i64::MIN, 64));
    }

    #[test]
    fn test_uimm_fits_bits() {
        assert!(uimm_fits_bits(u8::MAX.into(), 8));
        assert!(uimm_fits_bits(u16::MAX.into(), 16));
        assert!(uimm_fits_bits(u32::MAX.into(), 32));
        assert!(uimm_fits_bits(u64::MAX, 64));
    }

    #[test]
    fn test_add_reg() {
        let cb = compile(|cb| add(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: add x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"2000028b");
    }

    #[test]
    fn test_add_uimm() {
        let cb = compile(|cb| add(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: add x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c0091");
    }

    #[test]
    fn test_add_imm_positive() {
        let cb = compile(|cb| add(cb, X0, X1, A64Opnd::new_imm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: add x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c0091");
    }

    #[test]
    fn test_add_imm_negative() {
        let cb = compile(|cb| add(cb, X0, X1, A64Opnd::new_imm(-7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sub x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00d1");
    }

    #[test]
    fn test_adds_reg() {
        let cb = compile(|cb| adds(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adds x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"200002ab");
    }

    #[test]
    fn test_adds_uimm() {
        let cb = compile(|cb| adds(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adds x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00b1");
    }

    #[test]
    fn test_adds_imm_positive() {
        let cb = compile(|cb| adds(cb, X0, X1, A64Opnd::new_imm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adds x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00b1");
    }

    #[test]
    fn test_adds_imm_negative() {
        let cb = compile(|cb| adds(cb, X0, X1, A64Opnd::new_imm(-7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: subs x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00f1");
    }

    #[test]
    fn test_adr() {
        let cb = compile(|cb| adr(cb, X10, A64Opnd::new_imm(20)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adr x10, #0x14");
        assert_snapshot!(cb.hexdump(), @"aa000010");
    }

    #[test]
    fn test_adrp() {
        let cb = compile(|cb| adrp(cb, X10, A64Opnd::new_imm(0x8000)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adrp x10, #0x8000");
        assert_snapshot!(cb.hexdump(), @"4a000090");
    }

    #[test]
    fn test_and_register() {
        let cb = compile(|cb| and(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: and x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"2000028a");
    }

    #[test]
    fn test_and_immediate() {
        let cb = compile(|cb| and(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: and x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"20084092");
    }

    #[test]
    fn test_and_32b_immediate() {
        let cb = compile(|cb| and(cb, W0, W2, A64Opnd::new_uimm(0xfffff)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: and w0, w2, #0xfffff");
        assert_snapshot!(cb.hexdump(), @"404c0012");
    }

    #[test]
    fn test_ands_register() {
        let cb = compile(|cb| ands(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ands x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"200002ea");
    }

    #[test]
    fn test_ands_immediate() {
        let cb = compile(|cb| ands(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ands x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"200840f2");
    }

    #[test]
    fn test_asr() {
        let cb = compile(|cb| asr(cb, X20, X21, A64Opnd::new_uimm(10)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: asr x20, x21, #0xa");
        assert_snapshot!(cb.hexdump(), @"b4fe4a93");
    }

    #[test]
    fn test_bcond() {
        let offset = InstructionOffset::from_insns(0x100);
        let cb = compile(|cb| bcond(cb, Condition::NE, offset));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: b.ne #0x400");
        assert_snapshot!(cb.hexdump(), @"01200054");
    }

    #[test]
    fn test_b() {
        let offset = InstructionOffset::from_insns((1 << 25) - 1);
        let cb = compile(|cb| b(cb, offset));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: b #0x7fffffc");
        assert_snapshot!(cb.hexdump(), @"ffffff15");
    }

    #[test]
    #[should_panic]
    fn test_b_too_big() {
        // There are 26 bits available
        let offset = InstructionOffset::from_insns(1 << 25);
        compile(|cb| b(cb, offset));
    }

    #[test]
    #[should_panic]
    fn test_b_too_small() {
        // There are 26 bits available
        let offset = InstructionOffset::from_insns(-(1 << 25) - 1);
        compile(|cb| b(cb, offset));
    }

    #[test]
    fn test_bl() {
        let offset = InstructionOffset::from_insns(-(1 << 25));
        let cb = compile(|cb| bl(cb, offset));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: bl #0xfffffffff8000000");
        assert_snapshot!(cb.hexdump(), @"00000096");
    }

    #[test]
    #[should_panic]
    fn test_bl_too_big() {
        // There are 26 bits available
        let offset = InstructionOffset::from_insns(1 << 25);
        compile(|cb| bl(cb, offset));
    }

    #[test]
    #[should_panic]
    fn test_bl_too_small() {
        // There are 26 bits available
        let offset = InstructionOffset::from_insns(-(1 << 25) - 1);
        compile(|cb| bl(cb, offset));
    }

    #[test]
    fn test_blr() {
        let cb = compile(|cb| blr(cb, X20));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: blr x20");
        assert_snapshot!(cb.hexdump(), @"80023fd6");
    }

    #[test]
    fn test_br() {
        let cb = compile(|cb| br(cb, X20));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: br x20");
        assert_snapshot!(cb.hexdump(), @"80021fd6");
    }

    #[test]
    fn test_cbz() {
        let offset = InstructionOffset::from_insns(-1);
        let cb = compile(|cb| {
            cbz(cb, X0, offset);
            cbz(cb, W0, offset);
        });
        assert_disasm_snapshot!(cb.disasm(), @"
        0x0: cbz x0, #0xfffffffffffffffc
        0x4: cbz w0, #0
        ");
        assert_snapshot!(cb.hexdump(), @"e0ffffb4e0ffff34");
    }

    #[test]
    fn test_cbnz() {
        let offset = InstructionOffset::from_insns(2);
        let cb = compile(|cb| {
            cbnz(cb, X20, offset);
            cbnz(cb, W20, offset);
        });
        assert_disasm_snapshot!(cb.disasm(), @"
        0x0: cbnz x20, #8
        0x4: cbnz w20, #0xc
        ");
        assert_snapshot!(cb.hexdump(), @"540000b554000035");
    }

    #[test]
    fn test_brk_none() {
        let cb = compile(|cb| brk(cb, A64Opnd::None));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: brk #0xf000");
        assert_snapshot!(cb.hexdump(), @"00003ed4");
    }

    #[test]
    fn test_brk_uimm() {
        let cb = compile(|cb| brk(cb, A64Opnd::new_uimm(14)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: brk #0xe");
        assert_snapshot!(cb.hexdump(), @"c00120d4");
    }

    #[test]
    fn test_cmp_register() {
        let cb = compile(|cb| cmp(cb, X10, X11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: cmp x10, x11");
        assert_snapshot!(cb.hexdump(), @"5f010beb");
    }

    #[test]
    fn test_cmp_immediate() {
        let cb = compile(|cb| cmp(cb, X10, A64Opnd::new_uimm(14)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: cmp x10, #0xe");
        assert_snapshot!(cb.hexdump(), @"5f3900f1");
    }

    #[test]
    fn test_csel() {
        let cb = compile(|cb| csel(cb, X10, X11, X12, Condition::EQ));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: csel x10, x11, x12, eq");
        assert_snapshot!(cb.hexdump(), @"6a018c9a");
    }

    #[test]
    fn test_eor_register() {
        let cb = compile(|cb| eor(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: eor x10, x11, x12");
        assert_snapshot!(cb.hexdump(), @"6a010cca");
    }

    #[test]
    fn test_eor_immediate() {
        let cb = compile(|cb| eor(cb, X10, X11, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: eor x10, x11, #7");
        assert_snapshot!(cb.hexdump(), @"6a0940d2");
    }

    #[test]
    fn test_eor_32b_immediate() {
        let cb = compile(|cb| eor(cb, W9, W1, A64Opnd::new_uimm(0x80000001)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: eor w9, w1, #0x80000001");
        assert_snapshot!(cb.hexdump(), @"29040152");
    }

    #[test]
    fn test_stadd() {
        let cb = compile(|cb| stadd(cb, X10, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stadd x10, [x12]");
        assert_snapshot!(cb.hexdump(), @"9f012af8");
    }

    #[test]
    fn test_ldaddal() {
        let cb = compile(|cb| ldaddal(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldaddal x10, x11, [x12]");
        assert_snapshot!(cb.hexdump(), @"8b01eaf8");
    }

    #[test]
    fn test_ldaxr() {
        let cb = compile(|cb| ldaxr(cb, X10, X11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldaxr x10, [x11]");
        assert_snapshot!(cb.hexdump(), @"6afd5fc8");
    }

    #[test]
    fn test_ldp() {
        let cb = compile(|cb| ldp(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldp x10, x11, [x12, #0xd0]");
        assert_snapshot!(cb.hexdump(), @"8a2d4da9");
    }

    #[test]
    fn test_ldp_pre() {
        let cb = compile(|cb| ldp_pre(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldp x10, x11, [x12, #0xd0]!");
        assert_snapshot!(cb.hexdump(), @"8a2dcda9");
    }

    #[test]
    fn test_ldp_post() {
        let cb = compile(|cb| ldp_post(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldp x10, x11, [x12], #0xd0");
        assert_snapshot!(cb.hexdump(), @"8a2dcda8");
    }

    #[test]
    fn test_ldr() {
        let cb = compile(|cb| ldr(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldr x10, [x11, x12]");
        assert_snapshot!(cb.hexdump(), @"6a696cf8");
    }

    #[test]
    fn test_ldr_literal() {
        let cb = compile(|cb| ldr_literal(cb, X0, 10.into()));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldr x0, #0x28");
        assert_snapshot!(cb.hexdump(), @"40010058");
    }

    #[test]
    fn test_ldr_post() {
        let cb = compile(|cb| ldr_post(cb, X10, A64Opnd::new_mem(64, X11, 16)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldr x10, [x11], #0x10");
        assert_snapshot!(cb.hexdump(), @"6a0541f8");
    }

    #[test]
    fn test_ldr_pre() {
        let cb = compile(|cb| ldr_pre(cb, X10, A64Opnd::new_mem(64, X11, 16)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldr x10, [x11, #0x10]!");
        assert_snapshot!(cb.hexdump(), @"6a0d41f8");
    }

    #[test]
    fn test_ldrh() {
        let cb = compile(|cb| ldrh(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldrh w10, [x11, #0xc]");
        assert_snapshot!(cb.hexdump(), @"6a194079");
    }

    #[test]
    fn test_ldrh_pre() {
        let cb = compile(|cb| ldrh_pre(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldrh w10, [x11, #0xc]!");
        assert_snapshot!(cb.hexdump(), @"6acd4078");
    }

    #[test]
    fn test_ldrh_post() {
        let cb = compile(|cb| ldrh_post(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldrh w10, [x11], #0xc");
        assert_snapshot!(cb.hexdump(), @"6ac54078");
    }

    #[test]
    fn test_ldurh_memory() {
        let cb = compile(|cb| {
            ldurh(cb, W10, A64Opnd::new_mem(64, X1, 0));
            ldurh(cb, W10, A64Opnd::new_mem(64, X1, 123));
        });
        assert_disasm_snapshot!(cb.disasm(), @"
        0x0: ldurh w10, [x1]
        0x4: ldurh w10, [x1, #0x7b]
        ");
        assert_snapshot!(cb.hexdump(), @"2a0040782ab04778");
    }

    #[test]
    fn test_ldur_memory() {
        let cb = compile(|cb| ldur(cb, X0, A64Opnd::new_mem(64, X1, 123)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldur x0, [x1, #0x7b]");
        assert_snapshot!(cb.hexdump(), @"20b047f8");
    }

    #[test]
    fn test_ldur_register() {
        let cb = compile(|cb| ldur(cb, X0, X1));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldur x0, [x1]");
        assert_snapshot!(cb.hexdump(), @"200040f8");
    }

    #[test]
    fn test_ldursb() {
        let cb = compile(|cb| ldursb(cb, X10, A64Opnd::new_mem(8, X11, 123)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldursb x10, [x11, #0x7b]");
        assert_snapshot!(cb.hexdump(), @"6ab18738");
    }

    #[test]
    fn test_ldursh() {
        let cb = compile(|cb| ldursh(cb, X10, A64Opnd::new_mem(16, X11, 123)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldursh x10, [x11, #0x7b]");
        assert_snapshot!(cb.hexdump(), @"6ab18778");
    }

    #[test]
    fn test_ldursw() {
        let cb = compile(|cb| ldursw(cb, X10, A64Opnd::new_mem(32, X11, 123)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ldursw x10, [x11, #0x7b]");
        assert_snapshot!(cb.hexdump(), @"6ab187b8");
    }

    #[test]
    fn test_lsl() {
        let cb = compile(|cb| lsl(cb, X10, X11, A64Opnd::new_uimm(14)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: lsl x10, x11, #0xe");
        assert_snapshot!(cb.hexdump(), @"6ac572d3");
    }

    #[test]
    fn test_lsr() {
        let cb = compile(|cb| lsr(cb, X10, X11, A64Opnd::new_uimm(14)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: lsr x10, x11, #0xe");
        assert_snapshot!(cb.hexdump(), @"6afd4ed3");
    }

    #[test]
    fn test_mov_registers() {
        let cb = compile(|cb| mov(cb, X10, X11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov x10, x11");
        assert_snapshot!(cb.hexdump(), @"ea030baa");
    }

    #[test]
    fn test_mov_immediate() {
        let cb = compile(|cb| mov(cb, X10, A64Opnd::new_uimm(0x5555555555555555)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov x10, #0x5555555555555555");
        assert_snapshot!(cb.hexdump(), @"eaf300b2");
    }

    #[test]
    fn test_mov_32b_immediate() {
        let cb = compile(|cb| mov(cb, W10, A64Opnd::new_uimm(0x80000001)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov w10, #-0x7fffffff");
        assert_snapshot!(cb.hexdump(), @"ea070132");
    }
    #[test]
    fn test_mov_into_sp() {
        let cb = compile(|cb| mov(cb, X31, X0));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov sp, x0");
        assert_snapshot!(cb.hexdump(), @"1f000091");
    }

    #[test]
    fn test_mov_from_sp() {
        let cb = compile(|cb| mov(cb, X0, X31));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov x0, sp");
        assert_snapshot!(cb.hexdump(), @"e0030091");
    }

    #[test]
    fn test_movk() {
        let cb = compile(|cb| movk(cb, X0, A64Opnd::new_uimm(123), 16));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: movk x0, #0x7b, lsl #16");
        assert_snapshot!(cb.hexdump(), @"600fa0f2");
    }

    #[test]
    fn test_movn() {
        let cb = compile(|cb| movn(cb, X0, A64Opnd::new_uimm(123), 16));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov x0, #-0x7b0001");
        assert_snapshot!(cb.hexdump(), @"600fa092");
    }

    #[test]
    fn test_movz() {
        let cb = compile(|cb| movz(cb, X0, A64Opnd::new_uimm(123), 16));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mov x0, #0x7b0000");
        assert_snapshot!(cb.hexdump(), @"600fa0d2");
    }

    #[test]
    fn test_mrs() {
        let cb = compile(|cb| mrs(cb, X10, SystemRegister::NZCV));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mrs x10, nzcv");
        assert_snapshot!(cb.hexdump(), @"0a423bd5");
    }

    #[test]
    fn test_msr() {
        let cb = compile(|cb| msr(cb, SystemRegister::NZCV, X10));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: msr nzcv, x10");
        assert_snapshot!(cb.hexdump(), @"0a421bd5");
    }

    #[test]
    fn test_mul() {
        let cb = compile(|cb| mul(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mul x10, x11, x12");
        assert_snapshot!(cb.hexdump(), @"6a7d0c9b");
    }

    #[test]
    fn test_mvn() {
        let cb = compile(|cb| mvn(cb, X10, X11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: mvn x10, x11");
        assert_snapshot!(cb.hexdump(), @"ea032baa");
    }

    #[test]
    fn test_nop() {
        let cb = compile(nop);
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: nop");
        assert_snapshot!(cb.hexdump(), @"1f2003d5");
    }

    #[test]
    fn test_orn() {
        let cb = compile(|cb| orn(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: orn x10, x11, x12");
        assert_snapshot!(cb.hexdump(), @"6a012caa");
    }

    #[test]
    fn test_orr_register() {
        let cb = compile(|cb| orr(cb, X10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: orr x10, x11, x12");
        assert_snapshot!(cb.hexdump(), @"6a010caa");
    }

    #[test]
    fn test_orr_immediate() {
        let cb = compile(|cb| orr(cb, X10, X11, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: orr x10, x11, #7");
        assert_snapshot!(cb.hexdump(), @"6a0940b2");
    }

    #[test]
    fn test_orr_32b_immediate() {
        let cb = compile(|cb| orr(cb, W10, W11, A64Opnd::new_uimm(1)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: orr w10, w11, #1");
        assert_snapshot!(cb.hexdump(), @"6a010032");
    }

    #[test]
    fn test_rev() {
        let cb = compile(|cb| rev(cb, X10, X11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: rev x10, x11");
        assert_snapshot!(cb.hexdump(), @"6a0dc0da");
    }

    #[test]
    fn test_rev_32b() {
        let cb = compile(|cb| rev(cb, W10, W11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: rev w10, w11");
        assert_snapshot!(cb.hexdump(), @"6a09c05a");
    }

    #[test]
    fn test_rev16() {
        let cb = compile(|cb| rev16(cb, W10, W11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: rev16 w10, w11");
        assert_snapshot!(cb.hexdump(), @"6a05c05a");
    }

    #[test]
    fn test_ret_none() {
        let cb = compile(|cb| ret(cb, A64Opnd::None));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ret");
        assert_snapshot!(cb.hexdump(), @"c0035fd6");
    }

    #[test]
    fn test_ret_register() {
        let cb = compile(|cb| ret(cb, X20));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: ret x20");
        assert_snapshot!(cb.hexdump(), @"80025fd6");
    }

    #[test]
    fn test_stlxr() {
        let cb = compile(|cb| stlxr(cb, W10, X11, X12));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stlxr w10, x11, [x12]");
        assert_snapshot!(cb.hexdump(), @"8bfd0ac8");
    }

    #[test]
    fn test_stp() {
        let cb = compile(|cb| stp(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stp x10, x11, [x12, #0xd0]");
        assert_snapshot!(cb.hexdump(), @"8a2d0da9");
    }

    #[test]
    fn test_stp_pre() {
        let cb = compile(|cb| stp_pre(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stp x10, x11, [x12, #0xd0]!");
        assert_snapshot!(cb.hexdump(), @"8a2d8da9");
    }

    #[test]
    fn test_stp_post() {
        let cb = compile(|cb| stp_post(cb, X10, X11, A64Opnd::new_mem(64, X12, 208)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stp x10, x11, [x12], #0xd0");
        assert_snapshot!(cb.hexdump(), @"8a2d8da8");
    }

    #[test]
    fn test_stp_pre_same_reg() {
        // Unlike LDP, storing the same register twice is well-defined.
        let cb = compile(|cb| stp_pre(cb, X31, X31, A64Opnd::new_mem(64, X31, -16)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stp xzr, xzr, [sp, #-0x10]!");
        assert_snapshot!(cb.hexdump(), @"ff7fbfa9");
    }

    #[test]
    #[should_panic]
    fn test_stp_pre_write_back_to_source() {
        compile(|cb| stp_pre(cb, X0, X0, A64Opnd::new_mem(64, X0, -16)));
    }

    #[test]
    #[should_panic]
    fn test_stp_post_write_back_to_source() {
        compile(|cb| stp_post(cb, X0, X0, A64Opnd::new_mem(64, X0, -16)));
    }

    #[test]
    fn test_str_post() {
        let cb = compile(|cb| str_post(cb, X10, A64Opnd::new_mem(64, X11, -16)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: str x10, [x11], #0xfffffffffffffff0");
        assert_snapshot!(cb.hexdump(), @"6a051ff8");
    }

    #[test]
    fn test_str_pre() {
        let cb = compile(|cb| str_pre(cb, X10, A64Opnd::new_mem(64, X11, -16)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: str x10, [x11, #-0x10]!");
        assert_snapshot!(cb.hexdump(), @"6a0d1ff8");
    }

    #[test]
    fn test_strh() {
        let cb = compile(|cb| strh(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: strh w10, [x11, #0xc]");
        assert_snapshot!(cb.hexdump(), @"6a190079");
    }

    #[test]
    fn test_strh_pre() {
        let cb = compile(|cb| strh_pre(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: strh w10, [x11, #0xc]!");
        assert_snapshot!(cb.hexdump(), @"6acd0078");
    }

    #[test]
    fn test_strh_post() {
        let cb = compile(|cb| strh_post(cb, W10, A64Opnd::new_mem(64, X11, 12)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: strh w10, [x11], #0xc");
        assert_snapshot!(cb.hexdump(), @"6ac50078");
    }

    #[test]
    fn test_stur_64_bits() {
        let cb = compile(|cb| stur(cb, X10, A64Opnd::new_mem(64, X11, 128)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stur x10, [x11, #0x80]");
        assert_snapshot!(cb.hexdump(), @"6a0108f8");
    }

    #[test]
    fn test_stur_32_bits() {
        let cb = compile(|cb| stur(cb, X10, A64Opnd::new_mem(32, X11, 128)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: stur w10, [x11, #0x80]");
        assert_snapshot!(cb.hexdump(), @"6a0108b8");
    }

    #[test]
    fn test_sub_reg() {
        let cb = compile(|cb| sub(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sub x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"200002cb");
    }

    #[test]
    fn test_sub_uimm() {
        let cb = compile(|cb| sub(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sub x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00d1");
    }

    #[test]
    fn test_sub_imm_positive() {
        let cb = compile(|cb| sub(cb, X0, X1, A64Opnd::new_imm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sub x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00d1");
    }

    #[test]
    fn test_sub_imm_negative() {
        let cb = compile(|cb| sub(cb, X0, X1, A64Opnd::new_imm(-7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: add x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c0091");
    }

    #[test]
    fn test_subs_reg() {
        let cb = compile(|cb| subs(cb, X0, X1, X2));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: subs x0, x1, x2");
        assert_snapshot!(cb.hexdump(), @"200002eb");
    }

    #[test]
    fn test_subs_imm_positive() {
        let cb = compile(|cb| subs(cb, X0, X1, A64Opnd::new_imm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: subs x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00f1");
    }

    #[test]
    fn test_subs_imm_negative() {
        let cb = compile(|cb| subs(cb, X0, X1, A64Opnd::new_imm(-7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: adds x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00b1");
    }

    #[test]
    fn test_subs_uimm() {
        let cb = compile(|cb| subs(cb, X0, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: subs x0, x1, #7");
        assert_snapshot!(cb.hexdump(), @"201c00f1");
    }

    #[test]
    fn test_sxth() {
        let cb = compile(|cb| sxth(cb, X10, W11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sxth x10, w11");
        assert_snapshot!(cb.hexdump(), @"6a3d4093");
    }

    #[test]
    fn test_sxtw() {
        let cb = compile(|cb| sxtw(cb, X10, W11));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: sxtw x10, w11");
        assert_snapshot!(cb.hexdump(), @"6a7d4093");
    }

    #[test]
    fn test_tbnz() {
        let cb = compile(|cb| tbnz(cb, X10, A64Opnd::UImm(10), A64Opnd::Imm(2)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: tbnz w10, #0xa, #8");
        assert_snapshot!(cb.hexdump(), @"4a005037");
    }

    #[test]
    fn test_tbz() {
        let cb = compile(|cb| tbz(cb, X10, A64Opnd::UImm(10), A64Opnd::Imm(2)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: tbz w10, #0xa, #8");
        assert_snapshot!(cb.hexdump(), @"4a005036");
    }

    #[test]
    fn test_tst_register() {
        let cb = compile(|cb| tst(cb, X0, X1));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: tst x0, x1");
        assert_snapshot!(cb.hexdump(), @"1f0001ea");
    }

    #[test]
    fn test_tst_immediate() {
        let cb = compile(|cb| tst(cb, X1, A64Opnd::new_uimm(7)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: tst x1, #7");
        assert_snapshot!(cb.hexdump(), @"3f0840f2");
    }

    #[test]
    fn test_tst_32b_immediate() {
        let cb = compile(|cb| tst(cb, W0, A64Opnd::new_uimm(0xffff)));
        assert_disasm_snapshot!(cb.disasm(), @"  0x0: tst w0, #0xffff");
        assert_snapshot!(cb.hexdump(), @"1f3c0072");
    }

    #[test]
    fn test_add_extend_various_regs() {
        let mut cb = CodeBlock::new_dummy();

        add_extended(&mut cb, X10, X11, X9);
        add_extended(&mut cb, X30, X30, X30);
        add_extended(&mut cb, X31, X31, X31);

        assert_disasm_snapshot!(cb.disasm(), @"
            0x0: add x10, x11, x9, uxtx
            0x4: add x30, x30, x30, uxtx
            0x8: add sp, sp, xzr
        ");
        assert_snapshot!(cb.hexdump(), @"6a61298bde633e8bff633f8b");
    }
}
