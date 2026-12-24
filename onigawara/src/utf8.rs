//! The functions of enc/utf_8.c that matching calls for every character,
//! in Rust, so that a UTF-8 subject needs no call into C for them. Each
//! returns what its C counterpart returns, broken sequences included.

#![forbid(unsafe_code)]

use crate::enc::CodePoint;

const INVALID: i32 = -1; /* ONIGENC_CONSTRUCT_MBCLEN_INVALID() */

/// `ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(n)`
const fn need_more(n: i32) -> i32 {
    -1 - n
}

/// `EncLen_UTF8`: the length announced by the first byte of a character.
const fn announced_len(b: u8) -> i32 {
    match b {
        0xc0..=0xdf => 2,
        0xe0..=0xef => 3,
        0xf0..=0xf4 => 4,
        _ => 1,
    }
}

const ACCEPT: i8 = -1;
const FAILURE: i8 = -2;

/// `trans`: the state after a byte in each of the states S0 to S7.
static TRANS: [[i8; 256]; 8] = {
    let mut t = [[FAILURE; 256]; 8];
    let mut i = 0;
    while i < 256 {
        let b = i as u8;
        t[0][i] = match b {
            0x00..=0x7f => ACCEPT,
            0xc2..=0xdf => 1,
            0xe0 => 2,
            0xe1..=0xec | 0xee..=0xef => 3,
            0xed => 4,
            0xf0 => 5,
            0xf1..=0xf3 => 6,
            0xf4 => 7,
            _ => FAILURE,
        };
        if matches!(b, 0x80..=0xbf) {
            t[1][i] = ACCEPT;
            t[3][i] = 1;
            t[6][i] = 3;
        }
        if matches!(b, 0xa0..=0xbf) {
            t[2][i] = 1;
        }
        if matches!(b, 0x80..=0x9f) {
            t[4][i] = 1;
        }
        if matches!(b, 0x90..=0xbf) {
            t[5][i] = 3;
        }
        if matches!(b, 0x80..=0x8f) {
            t[7][i] = 3;
        }
        i += 1;
    }
    t
};

/// `mbc_enc_len`: the `ONIGENC_MBCLEN_*` result for the character at `p`,
/// which must lie before `end`.
#[inline]
pub fn precise_len(s: &[u8], p: usize, end: usize) -> i32 {
    let b0 = s[p];
    let mut state = TRANS[0][b0 as usize];
    for n in 1..5 {
        match state {
            ACCEPT => return n,
            FAILURE => return INVALID,
            _ if n == 4 => return INVALID,
            _ if p + n as usize == end => return need_more(announced_len(b0) - n),
            _ => state = TRANS[state as usize][s[p + n as usize] as usize],
        }
    }
    INVALID
}

/// `mbc_to_code` for the character at `p`, which must lie before `end`.
#[inline]
pub fn to_code(s: &[u8], p: usize, end: usize) -> CodePoint {
    decode(s, p, end).0
}

/// `mbc_to_code` and `mbc_enc_len` together, reading the bytes once.
#[inline]
pub fn decode(s: &[u8], p: usize, end: usize) -> (CodePoint, i32) {
    // Fully validated short sequences need no second pass over their bytes.
    match &s[p..end] {
        [a @ 0..=0x7f, ..] => return (*a as u32, 1),
        [a @ 0xc2..=0xdf, b @ 0x80..=0xbf, ..] => {
            return (((*a as u32 & 31) << 6) | (*b as u32 & 63), 2);
        }
        [a @ (0xe1..=0xec | 0xee..=0xef), b @ 0x80..=0xbf, c @ 0x80..=0xbf, ..] => {
            return (((*a as u32 & 15) << 12) | ((*b as u32 & 63) << 6) | (*c as u32 & 63), 3);
        }
        _ => {}
    }
    let len = precise_len(s, p, end);
    (code_of(s, p, len), len)
}

#[inline]
fn code_of(s: &[u8], p: usize, len: i32) -> CodePoint {
    let c = CodePoint::from(s[p]);
    if len > 1 {
        let len = len as usize;
        let mut n = c & ((1 << (7 - len)) - 1);
        for &b in &s[p + 1..p + len] {
            n = (n << 6) | CodePoint::from(b & 0x3f);
        }
        n
    } else if c > 0xfd {
        /* USE_INVALID_CODE_SCHEME */
        if c == 0xfe { 0xffff_fffe } else { 0xffff_ffff }
    } else {
        c
    }
}

/// `left_adjust_char_head` for `start < p < s.len()`.
#[inline]
pub fn left_adjust_char_head(s: &[u8], start: usize, p: usize) -> usize {
    let mut q = p;
    while q > start && s[q] & 0xc0 == 0x80 {
        q -= 1;
    }
    q
}

pub fn encoded_len(c: CodePoint) -> i32 {
    match c {
        0..=0x7f | 0xffff_fffe.. => 1,
        0x80..=0x7ff => 2,
        0x800..=0xffff => 3,
        0x10000..=0x10ffff => 4,
        _ => crate::error::ONIGERR_TOO_BIG_WIDE_CHAR_VALUE,
    }
}

pub fn encode(c: CodePoint, buf: &mut [u8]) -> i32 {
    if let Some(ch) = char::from_u32(c) {
        return ch.encode_utf8(buf).len() as i32;
    }
    // Ruby's encoder also handles surrogate code units and two byte sentinels.
    match c {
        0xd800..=0xdfff => {
            buf[0] = 0xed;
            buf[1] = 0x80 | ((c >> 6) & 63) as u8;
            buf[2] = 0x80 | (c & 63) as u8;
            3
        }
        0xffff_fffe.. => {
            buf[0] = c as u8;
            1
        }
        _ => crate::error::ONIGERR_TOO_BIG_WIDE_CHAR_VALUE,
    }
}
