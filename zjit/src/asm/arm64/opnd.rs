use std::fmt;

/// Register file type on AArch64.
#[derive(Clone, Copy, Debug, Eq, Hash, PartialEq, Ord, PartialOrd)]
pub enum A64RegType {
    GP,
    FP,
}

/// This operand represents a register.
#[derive(Clone, Copy, Debug, Eq, Hash, PartialEq, Ord, PartialOrd)]
pub struct A64Reg
{
    // Size in bits
    pub num_bits: u8,

    // Register file (GP vs FP)
    pub reg_type: A64RegType,

    // Register index number
    pub reg_no: u8,
}

impl A64Reg {
    pub const fn gp(num_bits: u8, reg_no: u8) -> Self {
        Self { num_bits, reg_type: A64RegType::GP, reg_no }
    }

    pub const fn fp(num_bits: u8, reg_no: u8) -> Self {
        Self { num_bits, reg_type: A64RegType::FP, reg_no }
    }

    pub const fn is_fp(&self) -> bool {
        matches!(self.reg_type, A64RegType::FP)
    }

    pub fn with_num_bits(&self, num_bits: u8) -> Self {
        assert!(num_bits == 8 || num_bits == 16 || num_bits == 32 || num_bits == 64);
        Self { num_bits, reg_type: self.reg_type, reg_no: self.reg_no }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct A64Mem
{
    // Size in bits
    pub num_bits: u8,

    /// Base register number
    pub base_reg_no: u8,

    /// Constant displacement from the base, not scaled
    pub disp: i32,
}

impl A64Mem {
    pub fn new(num_bits: u8, reg: A64Opnd, disp: i32) -> Self {
        match reg {
            A64Opnd::Reg(reg) => {
                assert!(!reg.is_fp(), "Memory base register must be GP, got {reg}");
                Self { num_bits, base_reg_no: reg.reg_no, disp }
            },
            _ => panic!("Expected register operand")
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum A64Opnd
{
    // Dummy operand
    None,

    // Immediate value
    Imm(i64),

    // Unsigned immediate
    UImm(u64),

    // Register
    Reg(A64Reg),

    // Memory
    Mem(A64Mem)
}

impl A64Opnd {
    /// Create a new immediate value operand.
    pub fn new_imm(value: i64) -> Self {
        A64Opnd::Imm(value)
    }

    /// Create a new unsigned immediate value operand.
    pub fn new_uimm(value: u64) -> Self {
        A64Opnd::UImm(value)
    }

    /// Creates a new memory operand.
    pub fn new_mem(num_bits: u8, reg: A64Opnd, disp: i32) -> Self {
        A64Opnd::Mem(A64Mem::new(num_bits, reg, disp))
    }

    /// Convenience function to check if this operand is a register.
    pub fn is_reg(&self) -> bool {
        matches!(self, A64Opnd::Reg(_))
    }

    /// Unwrap a register from an operand.
    pub fn unwrap_reg(&self) -> A64Reg {
        match self {
            A64Opnd::Reg(reg) => *reg,
            _ => panic!("Expected register operand")
        }
    }
}

// argument registers
pub const X0_REG: A64Reg = A64Reg::gp(64, 0);
pub const X1_REG: A64Reg = A64Reg::gp(64, 1);
pub const X2_REG: A64Reg = A64Reg::gp(64, 2);
pub const X3_REG: A64Reg = A64Reg::gp(64, 3);
pub const X4_REG: A64Reg = A64Reg::gp(64, 4);
pub const X5_REG: A64Reg = A64Reg::gp(64, 5);
pub const X6_REG: A64Reg = A64Reg::gp(64, 6);
pub const X7_REG: A64Reg = A64Reg::gp(64, 7);

// caller-save registers
pub const X9_REG: A64Reg = A64Reg::gp(64, 9);
pub const X10_REG: A64Reg = A64Reg::gp(64, 10);
pub const X11_REG: A64Reg = A64Reg::gp(64, 11);
pub const X12_REG: A64Reg = A64Reg::gp(64, 12);
pub const X13_REG: A64Reg = A64Reg::gp(64, 13);
pub const X14_REG: A64Reg = A64Reg::gp(64, 14);
pub const X15_REG: A64Reg = A64Reg::gp(64, 15);
pub const X16_REG: A64Reg = A64Reg::gp(64, 16);
pub const X17_REG: A64Reg = A64Reg::gp(64, 17);

// callee-save registers
pub const X19_REG: A64Reg = A64Reg::gp(64, 19);
pub const X20_REG: A64Reg = A64Reg::gp(64, 20);
pub const X21_REG: A64Reg = A64Reg::gp(64, 21);
pub const X22_REG: A64Reg = A64Reg::gp(64, 22);

// frame pointer (base pointer)
pub const X29_REG: A64Reg = A64Reg::gp(64, 29);

// link register
pub const X30_REG: A64Reg = A64Reg::gp(64, 30);

// zero register
pub const XZR_REG: A64Reg = A64Reg::gp(64, 31);
pub const WZR_REG: A64Reg = A64Reg::gp(32, 31);

// 64-bit floating-point registers
pub const D0_REG:  A64Reg = A64Reg::fp(64, 0);
pub const D1_REG:  A64Reg = A64Reg::fp(64, 1);
pub const D2_REG:  A64Reg = A64Reg::fp(64, 2);
pub const D3_REG:  A64Reg = A64Reg::fp(64, 3);
pub const D4_REG:  A64Reg = A64Reg::fp(64, 4);
pub const D5_REG:  A64Reg = A64Reg::fp(64, 5);
pub const D6_REG:  A64Reg = A64Reg::fp(64, 6);
pub const D7_REG:  A64Reg = A64Reg::fp(64, 7);
pub const D8_REG:  A64Reg = A64Reg::fp(64, 8);
pub const D9_REG:  A64Reg = A64Reg::fp(64, 9);
pub const D10_REG: A64Reg = A64Reg::fp(64, 10);
pub const D11_REG: A64Reg = A64Reg::fp(64, 11);
pub const D12_REG: A64Reg = A64Reg::fp(64, 12);
pub const D13_REG: A64Reg = A64Reg::fp(64, 13);
pub const D14_REG: A64Reg = A64Reg::fp(64, 14);
pub const D15_REG: A64Reg = A64Reg::fp(64, 15);
pub const D16_REG: A64Reg = A64Reg::fp(64, 16);
pub const D17_REG: A64Reg = A64Reg::fp(64, 17);
pub const D18_REG: A64Reg = A64Reg::fp(64, 18);
pub const D19_REG: A64Reg = A64Reg::fp(64, 19);
pub const D20_REG: A64Reg = A64Reg::fp(64, 20);
pub const D21_REG: A64Reg = A64Reg::fp(64, 21);
pub const D22_REG: A64Reg = A64Reg::fp(64, 22);
pub const D23_REG: A64Reg = A64Reg::fp(64, 23);
pub const D24_REG: A64Reg = A64Reg::fp(64, 24);
pub const D25_REG: A64Reg = A64Reg::fp(64, 25);
pub const D26_REG: A64Reg = A64Reg::fp(64, 26);
pub const D27_REG: A64Reg = A64Reg::fp(64, 27);
pub const D28_REG: A64Reg = A64Reg::fp(64, 28);
pub const D29_REG: A64Reg = A64Reg::fp(64, 29);
pub const D30_REG: A64Reg = A64Reg::fp(64, 30);
pub const D31_REG: A64Reg = A64Reg::fp(64, 31);

// 64-bit registers
pub const X0: A64Opnd = A64Opnd::Reg(X0_REG);
pub const X1: A64Opnd = A64Opnd::Reg(X1_REG);
pub const X2: A64Opnd = A64Opnd::Reg(X2_REG);
pub const X3: A64Opnd = A64Opnd::Reg(X3_REG);
pub const X4: A64Opnd = A64Opnd::Reg(X4_REG);
pub const X5: A64Opnd = A64Opnd::Reg(X5_REG);
pub const X6: A64Opnd = A64Opnd::Reg(X6_REG);
pub const X7: A64Opnd = A64Opnd::Reg(X7_REG);
pub const X8: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 8));
pub const X9: A64Opnd = A64Opnd::Reg(X9_REG);
pub const X10: A64Opnd = A64Opnd::Reg(X10_REG);
pub const X11: A64Opnd = A64Opnd::Reg(X11_REG);
pub const X12: A64Opnd = A64Opnd::Reg(X12_REG);
pub const X13: A64Opnd = A64Opnd::Reg(X13_REG);
pub const X14: A64Opnd = A64Opnd::Reg(X14_REG);
pub const X15: A64Opnd = A64Opnd::Reg(X15_REG);
pub const X16: A64Opnd = A64Opnd::Reg(X16_REG);
pub const X17: A64Opnd = A64Opnd::Reg(X17_REG);
pub const X18: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 18));
pub const X19: A64Opnd = A64Opnd::Reg(X19_REG);
pub const X20: A64Opnd = A64Opnd::Reg(X20_REG);
pub const X21: A64Opnd = A64Opnd::Reg(X21_REG);
pub const X22: A64Opnd = A64Opnd::Reg(X22_REG);
pub const X23: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 23));
pub const X24: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 24));
pub const X25: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 25));
pub const X26: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 26));
pub const X27: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 27));
pub const X28: A64Opnd = A64Opnd::Reg(A64Reg::gp(64, 28));
pub const X29: A64Opnd = A64Opnd::Reg(X29_REG);
pub const X30: A64Opnd = A64Opnd::Reg(X30_REG);
pub const X31: A64Opnd = A64Opnd::Reg(XZR_REG);

// 32-bit registers
pub const W0: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 0));
pub const W1: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 1));
pub const W2: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 2));
pub const W3: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 3));
pub const W4: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 4));
pub const W5: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 5));
pub const W6: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 6));
pub const W7: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 7));
pub const W8: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 8));
pub const W9: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 9));
pub const W10: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 10));
pub const W11: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 11));
pub const W12: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 12));
pub const W13: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 13));
pub const W14: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 14));
pub const W15: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 15));
pub const W16: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 16));
pub const W17: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 17));
pub const W18: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 18));
pub const W19: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 19));
pub const W20: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 20));
pub const W21: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 21));
pub const W22: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 22));
pub const W23: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 23));
pub const W24: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 24));
pub const W25: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 25));
pub const W26: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 26));
pub const W27: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 27));
pub const W28: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 28));
pub const W29: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 29));
pub const W30: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 30));
pub const W31: A64Opnd = A64Opnd::Reg(A64Reg::gp(32, 31));

// 64-bit floating-point register operands
pub const D0:  A64Opnd = A64Opnd::Reg(D0_REG);
pub const D1:  A64Opnd = A64Opnd::Reg(D1_REG);
pub const D2:  A64Opnd = A64Opnd::Reg(D2_REG);
pub const D3:  A64Opnd = A64Opnd::Reg(D3_REG);
pub const D4:  A64Opnd = A64Opnd::Reg(D4_REG);
pub const D5:  A64Opnd = A64Opnd::Reg(D5_REG);
pub const D6:  A64Opnd = A64Opnd::Reg(D6_REG);
pub const D7:  A64Opnd = A64Opnd::Reg(D7_REG);
pub const D16: A64Opnd = A64Opnd::Reg(D16_REG);
pub const D17: A64Opnd = A64Opnd::Reg(D17_REG);

// C argument registers
pub const C_ARG_REGS: [A64Opnd; 8] = [X0, X1, X2, X3, X4, X5, X6, X7];
pub const C_ARG_REGREGS: [A64Reg; 8] = [X0_REG, X1_REG, X2_REG, X3_REG, X4_REG, X5_REG, X6_REG, X7_REG];
pub const FP_C_ARG_REGREGS: [A64Reg; 8] = [D0_REG, D1_REG, D2_REG, D3_REG, D4_REG, D5_REG, D6_REG, D7_REG];

impl fmt::Display for A64Reg {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.is_fp() && self.num_bits == 64 {
            return write!(f, "d{}", self.reg_no);
        }
        match A64Opnd::Reg(*self) {
            X0  => write!(f, "x0"),
            X1  => write!(f, "x1"),
            X2  => write!(f, "x2"),
            X3  => write!(f, "x3"),
            X4  => write!(f, "x4"),
            X5  => write!(f, "x5"),
            X6  => write!(f, "x6"),
            X7  => write!(f, "x7"),
            X8  => write!(f, "x8"),
            X9  => write!(f, "x9"),
            X10 => write!(f, "x10"),
            X11 => write!(f, "x11"),
            X12 => write!(f, "x12"),
            X13 => write!(f, "x13"),
            X14 => write!(f, "x14"),
            X15 => write!(f, "x15"),
            X16 => write!(f, "x16"),
            X17 => write!(f, "x17"),
            X18 => write!(f, "x18"),
            X19 => write!(f, "x19"),
            X20 => write!(f, "x20"),
            X21 => write!(f, "x21"),
            X22 => write!(f, "x22"),
            X23 => write!(f, "x23"),
            X24 => write!(f, "x24"),
            X25 => write!(f, "x25"),
            X26 => write!(f, "x26"),
            X27 => write!(f, "x27"),
            X28 => write!(f, "x28"),
            X29 => write!(f, "x29"),
            X30 => write!(f, "x30"),
            X31 => write!(f, "x31"),
            W0  => write!(f, "w0"),
            W1  => write!(f, "w1"),
            W2  => write!(f, "w2"),
            W3  => write!(f, "w3"),
            W4  => write!(f, "w4"),
            W5  => write!(f, "w5"),
            W6  => write!(f, "w6"),
            W7  => write!(f, "w7"),
            W8  => write!(f, "w8"),
            W9  => write!(f, "w9"),
            W10 => write!(f, "w10"),
            W11 => write!(f, "w11"),
            W12 => write!(f, "w12"),
            W13 => write!(f, "w13"),
            W14 => write!(f, "w14"),
            W15 => write!(f, "w15"),
            W16 => write!(f, "w16"),
            W17 => write!(f, "w17"),
            W18 => write!(f, "w18"),
            W19 => write!(f, "w19"),
            W20 => write!(f, "w20"),
            W21 => write!(f, "w21"),
            W22 => write!(f, "w22"),
            W23 => write!(f, "w23"),
            W24 => write!(f, "w24"),
            W25 => write!(f, "w25"),
            W26 => write!(f, "w26"),
            W27 => write!(f, "w27"),
            W28 => write!(f, "w28"),
            W29 => write!(f, "w29"),
            W30 => write!(f, "w30"),
            W31 => write!(f, "w31"),
            _ => write!(f, "{self:?}"),
        }
    }
}
