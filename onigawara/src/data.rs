//! What the operations refer to: the bytes of strings, and the characters that
//! a class cannot tell alone. Numbers are in the byte order of the machine and
//! not aligned.
//!
//! The first byte of such characters is one of these. A set of bytes follows,
//! or the ranges of characters after the size of their table, or both.

pub const CHAR_SET: u8 = 0;
pub const CHAR_WIDE: u8 = 1;
pub const CHAR_MIX: u8 = 2;
pub const CHAR_SET_NOT: u8 = 3;
pub const CHAR_WIDE_NOT: u8 = 4;
pub const CHAR_MIX_NOT: u8 = 5;
/// Nothing follows these. The first takes no newline.
pub const CHAR_ANY: u8 = 6;
pub const CHAR_ANY_ML: u8 = 7;
pub const CHAR_WORD: u8 = 8;
pub const CHAR_NOT_WORD: u8 = 9;
pub const CHAR_ASCII_WORD: u8 = 10;
pub const CHAR_NOT_ASCII_WORD: u8 = 11;

pub const SIZE_SET: usize = 32;

/// The most bytes of that and of the operations.
pub const MAX_COMPILED_PROGRAM_SIZE: usize = 64 << 20;

/// A read past the end is a bug in what wrote the data, so it panics.
#[derive(Clone, Copy)]
pub struct Reader<'a> {
    pub p: &'a [u8],
}

impl<'a> Reader<'a> {
    #[inline]
    pub fn u8(&self, at: usize) -> u8 {
        self.p[at]
    }
    #[inline]
    pub fn i16(&self, at: usize) -> i16 {
        i16::from_ne_bytes(self.p[at..at + 2].try_into().unwrap())
    }
    #[inline]
    pub fn i32(&self, at: usize) -> i32 {
        i32::from_ne_bytes(self.p[at..at + 4].try_into().unwrap())
    }
    #[inline]
    pub fn u32(&self, at: usize) -> u32 {
        u32::from_ne_bytes(self.p[at..at + 4].try_into().unwrap())
    }
    #[inline]
    pub fn bytes(&self, at: usize, len: usize) -> &'a [u8] {
        &self.p[at..at + len]
    }
}
