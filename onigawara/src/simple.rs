//! A small matcher for the programs of everyday patterns.
//!
//! It runs the compiled program as is, for UTF-8 or a single-byte encoding,
//! with a fixed stack and a bound on the work. It looks at the next byte before it
//! pushes an alternative, so most patterns run without backtracking. When it
//! meets a limit or a byte it does not know, the VM starts over.

use crate::bytecode::*;
use crate::compile::{Regex, SearchTable};
use crate::exec::{ONIG_REGION_NOTPOS, Pos, Region, char_op_len, in_code_range};
use crate::syntax::*;

/// Steps before the VM takes over. A program with many alternatives gets some
/// for each.
pub(crate) const MAX_STEPS: usize = 1024;
/// The bytes that a loop reads in a step.
const STRIDE: usize = 8;
const STACK: usize = 32;

pub(crate) enum Outcome {
    Match(usize),
    Mismatch,
    GiveUp,
}

pub(crate) struct Work {
    pub steps: usize,
    /// The steps of a search that started at `origin`. They are kept in
    /// proportion to the distance, as the VM can remember failures.
    pub spent: usize,
    pub origin: usize,
    /// What the VM would count as failures to turn the match cache on.
    pub fails: usize,
    /// Where the loop that starts the program, if any, stopped.
    pub lead: usize,
    /// Where \G matches.
    pub gpos: Pos,
    limit: usize,
    skip: Skip,
    stack: [Entry; STACK],
}

impl Default for Work {
    fn default() -> Self {
        Work { steps: 0, spent: 0, origin: 0, fails: 0, lead: 0, gpos: 0, limit: MAX_STEPS, skip: Skip::default(), stack: [Entry::Atomic; STACK] }
    }
}

impl Work {
    pub fn new(gpos: Pos, limit: usize) -> Self {
        Work { gpos, limit, ..Work::default() }
    }

    /// For a new search, maybe with another program.
    pub fn start(&mut self, gpos: Pos) {
        self.spent = 0;
        self.gpos = gpos;
        self.skip.pc = u32::MAX;
    }
}

#[derive(Clone, Copy)]
enum Entry {
    Atomic,
    Alt { pc: u32, s: u32 },
    /// The loop at `pc` can stop anywhere in `min..=max`.
    Run { pc: u32, min: u32, max: u32 },
    Start { group: u16, beg: u32, end: u32 },
    End { group: u16, end: u32 },
}

fn word(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b == b'_'
}

fn target(p: usize, addr: i32) -> usize {
    p.wrapping_add_signed(addr as isize)
}

const fn mask(ops: &[u8]) -> u128 {
    let mut m = 0;
    let mut i = 0;
    while i < ops.len() {
        m |= 1 << ops[i];
        i += 1;
    }
    m
}

/// The instructions that `run` knows whatever their operands are.
const KNOWN: u128 = mask(&[
    OP_END, OP_EXACT1, OP_EXACT2, OP_EXACT3, OP_EXACT4, OP_EXACT5, OP_EXACTN, OP_EXACTMB2N1, OP_EXACTMB2N2,
    OP_EXACTMB2N3, OP_EXACTMB2N, OP_EXACTMB3N, OP_EXACTMBN, OP_CCLASS, OP_CCLASS_NOT, OP_CCLASS_MB,
    OP_CCLASS_MB_NOT, OP_CCLASS_MIX, OP_CCLASS_MIX_NOT, OP_ANYCHAR, OP_ANYCHAR_ML, OP_ANYCHAR_STAR,
    OP_ANYCHAR_ML_STAR, OP_ANYCHAR_STAR_PEEK_NEXT, OP_ANYCHAR_ML_STAR_PEEK_NEXT, OP_WORD_BOUND, OP_NOT_WORD_BOUND,
    OP_BEGIN_POSITION,
    OP_ASCII_WORD, OP_NOT_ASCII_WORD, OP_ASCII_WORD_BOUND, OP_NOT_ASCII_WORD_BOUND, OP_BEGIN_BUF, OP_END_BUF,
    OP_BEGIN_LINE, OP_END_LINE, OP_SEMI_END_BUF, OP_MEMORY_START, OP_MEMORY_START_PUSH, OP_MEMORY_END,
    OP_MEMORY_END_PUSH, OP_JUMP, OP_PUSH, OP_PUSH_IF_PEEK_NEXT, OP_PUSH_STOP_BT, OP_POP_STOP_BT,
]);
/// These depend on their operands or on the encoding.
const SOMETIMES: u128 =
    mask(&[OP_EXACT1_IC, OP_EXACTN_IC, OP_WORD, OP_NOT_WORD, OP_REPEAT, OP_REPEAT_INC]);

/// Whether `run` can match `program`, which consists of the instructions in
/// the set `ops`.
pub(crate) fn supported(
    program: &[u8], ops: u128, options: u32, enc: crate::enc::Enc, repeats: &[crate::compile::RepeatRange],
) -> bool {
    if ops & !(KNOWN | SOMETIMES) != 0 {
        return false;
    }
    let utf8 = enc.is_utf8();
    if !(utf8 || enc.is_single_byte()) || !enc.is_ascii_compatible() || is_find_condition(options) || is_newline_crlf(options) {
        return false;
    }
    if ops & SOMETIMES == 0 {
        return true;
    }
    let prog = Reader { p: program };
    let mut p = 0;
    while p < program.len() {
        let op = program[p];
        p += 1;
        p += match op {
            OP_END | OP_BEGIN_BUF | OP_BEGIN_POSITION | OP_END_BUF | OP_BEGIN_LINE | OP_END_LINE | OP_SEMI_END_BUF | OP_PUSH_STOP_BT
            | OP_POP_STOP_BT | OP_ANYCHAR_STAR | OP_ANYCHAR_ML_STAR | OP_WORD_BOUND | OP_NOT_WORD_BOUND
            | OP_ASCII_WORD_BOUND | OP_NOT_ASCII_WORD_BOUND => 0,
            OP_ANYCHAR_STAR_PEEK_NEXT | OP_ANYCHAR_ML_STAR_PEEK_NEXT => 1,
            OP_EXACT2..=OP_EXACTMBN => {
                let (skip, n) = exact_len(prog, op, p);
                skip + n
            }
            OP_EXACT1_IC if program[p].is_ascii() => 1,
            OP_EXACTN_IC if prog.bytes(p + 4, prog.u32(p) as usize).is_ascii() => 4 + prog.u32(p) as usize,
            OP_MEMORY_START | OP_MEMORY_START_PUSH | OP_MEMORY_END | OP_MEMORY_END_PUSH => SIZE_MEMNUM as usize,
            OP_JUMP | OP_PUSH => 4,
            OP_PUSH_IF_PEEK_NEXT => 5,
            OP_REPEAT => {
                let id = prog.i16(p);
                let end = target(p + 6, prog.i32(p + 2));
                let x = p + 6;
                let Some(len) = char_op_len(prog, program[x], x + 1) else { return false };
                let inc = x + 1 + len;
                if (!utf8 && matches!(program[x], OP_WORD | OP_NOT_WORD))
                    || inc + SIZE_OP_REPEAT_INC as usize != end || program[inc] != OP_REPEAT_INC || prog.i16(inc + 1) != id
                    || usize::try_from(id).ok().and_then(|id| repeats.get(id)).is_none_or(|r| r.lower < 0 || r.upper < r.lower)
                {
                    return false;
                }
                end - p
            }
            OP_WORD | OP_NOT_WORD if !utf8 => return false,
            _ => match char_op_len(prog, op, p) {
                Some(n) => n,
                None => return false,
            },
        };
    }
    true
}

/// Where the bytes of a literal start after its operands at `p`, and how many
/// there are.
#[inline]
fn exact_len(prog: Reader, op: u8, p: usize) -> (usize, usize) {
    let count = |at: usize| prog.u32(at) as usize;
    match op {
        OP_EXACT1..=OP_EXACT5 => (0, usize::from(op - OP_EXACT1) + 1),
        OP_EXACTMB2N1..=OP_EXACTMB2N3 => (0, 2 * (usize::from(op - OP_EXACTMB2N1) + 1)),
        OP_EXACTMB2N => (4, 2 * count(p)),
        OP_EXACTMB3N => (4, 3 * count(p)),
        OP_EXACTMBN => (8, count(p) * count(p + 4)),
        _ => (4, count(p)),
    }
}

/// For `push: PUSH end; X; JUMP push; end:` with a one-character X, where X
/// is.
#[inline]
fn loop_body(prog: Reader, push: usize) -> Option<usize> {
    let x = push + 5 + usize::from(prog.u8(push) == OP_PUSH_IF_PEEK_NEXT);
    let end = target(x, prog.i32(push + 1));
    // Most other alternatives are told by where they jump.
    let jump = end.checked_sub(SIZE_OP_JUMP as usize).filter(|&jump| jump > x)?;
    if prog.u8(jump) != OP_JUMP || target(end, prog.i32(jump + 1)) != push {
        return None;
    }
    let one = match prog.u8(x) {
        OP_CCLASS | OP_CCLASS_NOT => jump == x + 1 + SIZE_BITSET as usize,
        op => char_op_len(prog, op, x + 1).is_some_and(|n| jump == x + 1 + n),
    };
    one.then_some(x)
}

/// Whether the one-character instruction at `x` takes the byte `c`, which is
/// a whole character.
#[inline]
fn accepts(prog: Reader, x: usize, c: u8) -> bool {
    match prog.u8(x) {
        OP_EXACT1 => prog.u8(x + 1) == c,
        OP_CCLASS | OP_CCLASS_MIX => prog.bitset_at(x + 1, c),
        OP_CCLASS_NOT | OP_CCLASS_MIX_NOT => !prog.bitset_at(x + 1, c),
        OP_ANYCHAR => c != b'\n',
        OP_ASCII_WORD | OP_WORD => word(c),
        OP_NOT_ASCII_WORD | OP_NOT_WORD => !word(c),
        OP_ANYCHAR_ML | OP_CCLASS_MB_NOT => true,
        _ => false,
    }
}

/// The end of the character at `s`, if the instruction at `x` takes it.
/// `bad` is set for a string that is not valid UTF-8.
#[inline]
fn step<const UTF8: bool>(prog: Reader, x: usize, sb: &[u8], s: usize, bad: &mut bool) -> Option<usize> {
    let c = *sb.get(s)?;
    if UTF8 && !c.is_ascii() {
        return step_wide(prog, x, sb, s, bad);
    }
    accepts(prog, x, c).then_some(s + 1)
}

fn step_wide(prog: Reader, x: usize, sb: &[u8], s: usize, bad: &mut bool) -> Option<usize> {
    let op = prog.u8(x);
    if op == OP_EXACT1 {
        return (prog.u8(x + 1) == sb[s]).then_some(s + 1);
    }
    let (code, len) = crate::utf8::decode(sb, s, sb.len());
    let Some(len) = usize::try_from(len).ok().filter(|&len| len > 1) else {
        *bad = true;
        return None;
    };
    let in_ranges = |p: usize| in_code_range(prog.bytes(p + 4, prog.u32(p) as usize), code);
    let mixed = x + 1 + SIZE_BITSET as usize;
    let ok = match op {
        OP_CCLASS => prog.bitset_at(x + 1, sb[s]),
        OP_CCLASS_NOT => !prog.bitset_at(x + 1, sb[s]),
        OP_CCLASS_MB => in_ranges(x + 1),
        OP_CCLASS_MB_NOT => !in_ranges(x + 1),
        OP_CCLASS_MIX => in_ranges(mixed),
        OP_CCLASS_MIX_NOT => !in_ranges(mixed),
        OP_WORD => crate::unicode::word(code),
        OP_NOT_WORD => !crate::unicode::word(code),
        op => matches!(op, OP_ANYCHAR | OP_ANYCHAR_ML | OP_NOT_ASCII_WORD),
    };
    ok.then_some(s + len)
}

/// The literal at `p`, if any.
#[inline]
fn literal(prog: Reader<'_>, p: usize) -> Option<&[u8]> {
    let op = prog.u8(p);
    matches!(op, OP_EXACT1..=OP_EXACTMBN).then(|| {
        let (skip, n) = exact_len(prog, op, p + 1);
        prog.bytes(p + 1 + skip, n)
    })
}

/// Whether a literal at `p` tells that the code there cannot match `text`.
#[inline]
fn misses(prog: Reader, p: usize, text: &[u8]) -> bool {
    let first = text.first();
    match prog.u8(p) {
        OP_EXACTN_IC => first.is_none_or(|c| c.is_ascii() && !c.eq_ignore_ascii_case(&prog.u8(p + 5))),
        _ => literal(prog, p).is_some_and(|lit| first != Some(&lit[0]) || !text.starts_with(lit)),
    }
}

/// Whether the code at `p` may match at `s`. False is exact.
#[inline]
fn may_start<const UTF8: bool>(prog: Reader, mut p: usize, sb: &[u8], s: usize, bad: &mut bool) -> bool {
    let c = sb.get(s);
    for _ in 0..8 {
        match prog.u8(p) {
            OP_MEMORY_START | OP_MEMORY_START_PUSH | OP_MEMORY_END | OP_MEMORY_END_PUSH => {
                p += SIZE_OP_MEMORY_START as usize;
            }
            op @ OP_EXACT1..=OP_EXACTMBN => return c == Some(&prog.u8(p + 1 + exact_len(prog, op, p + 1).0)),
            OP_END_BUF => return c.is_none(),
            // A loop that cannot begin leaves it to what follows.
            OP_PUSH => match loop_body(prog, p) {
                Some(x) if step::<UTF8>(prog, x, sb, s, bad).is_none() => p = target(p + 5, prog.i32(p + 1)),
                _ => return true,
            },
            op if char_op_len(prog, op, p + 1).is_some() => return step::<UTF8>(prog, p, sb, s, bad).is_some(),
            _ => return true,
        }
    }
    true
}

/// The end of the run of characters from `s`, at most `max` of them, that
/// the instruction at `x` takes, and their number.
#[inline]
fn take<const UTF8: bool>(prog: Reader, x: usize, sb: &[u8], s: usize, max: usize, bad: &mut bool) -> (usize, usize) {
    if UTF8 {
        let mut at = s;
        for n in 0..max {
            match step::<true>(prog, x, sb, at, bad) {
                Some(next) => at = next,
                None => return (at, n),
            }
        }
        return (at, max);
    }
    let text = &sb[s..s + max.min(sb.len() - s)];
    let n = match prog.u8(x) {
        OP_CCLASS => text.iter().position(|&c| !prog.bitset_at(x + 1, c)),
        OP_CCLASS_NOT => text.iter().position(|&c| prog.bitset_at(x + 1, c)),
        OP_ANYCHAR_ML => None,
        _ => text.iter().position(|&c| !accepts(prog, x, c)),
    };
    let n = n.unwrap_or(text.len());
    (s + n, n)
}

/// The last place in `min..=max` where a character, `next` if given, starts.
#[inline]
fn last_exit<const UTF8: bool>(sb: &[u8], min: usize, max: usize, next: Option<u8>) -> Option<usize> {
    match next {
        Some(c) => (min..=max).rev().find(|&i| sb.get(i) == Some(&c)),
        None if UTF8 => (min..=max).rev().find(|&i| sb.get(i).is_none_or(|c| c & 0xc0 != 0x80)),
        None => Some(max),
    }
}

/// Whether the characters before and after `s` are words.
fn words_around<const UTF8: bool>(sb: &[u8], s: usize, ascii: bool, bad: &mut bool) -> (bool, bool) {
    let mut at = |s: usize| match sb[s] {
        c if c.is_ascii() => word(c),
        _ if ascii => false,
        _ if UTF8 => {
            let (code, len) = crate::utf8::decode(sb, s, sb.len());
            *bad |= len < 2;
            crate::unicode::word(code)
        }
        _ => {
            *bad = true;
            false
        }
    };
    let before = s > 0 && at(last_exit::<UTF8>(sb, 0, s - 1, None).unwrap_or(0));
    (before, s < sb.len() && at(s))
}

pub(crate) const NO_LOOP: u32 = u32::MAX;

/// The loop over X in a program that starts with X+ or X*. A match cannot
/// start inside a run of X that failed as a whole, as it would have the same
/// places to go on from.
pub(crate) fn lead_loop(program: &[u8]) -> u32 {
    let prog = Reader { p: program };
    let mut p = 0;
    let mut first = None;
    loop {
        match program[p] {
            OP_MEMORY_START | OP_MEMORY_START_PUSH if first.is_none() => p += SIZE_OP_MEMORY_START as usize,
            OP_PUSH_STOP_BT if first.is_none() => p += 1,
            OP_PUSH | OP_PUSH_IF_PEEK_NEXT => {
                let Some(x) = loop_body(prog, p) else { return NO_LOOP };
                let end = target(x, prog.i32(p + 1)) - SIZE_OP_JUMP as usize;
                let same = first.is_none_or(|f: std::ops::Range<usize>| program[f] == program[x..end]);
                return if same { p as u32 } else { NO_LOOP };
            }
            op => match char_op_len(prog, op, p + 1) {
                Some(n) if first.is_none() => {
                    first = Some(p..p + 1 + n);
                    p += 1 + n;
                }
                _ => return NO_LOOP,
            },
        }
    }
}

/// A set of bytes.
#[derive(Clone, Copy, Default, PartialEq)]
struct Set([u64; 4]);

impl Set {
    const ALL: Set = Set([!0; 4]);
    /// The bytes that are not ASCII.
    const WIDE: Set = Set([0, 0, !0, !0]);
    /// What `word` accepts.
    const WORD: Set = Set([0x03ff_0000_0000_0000, 0x07ff_fffe_87ff_fffe, 0, 0]);

    fn of(bytes: &[u8]) -> Set {
        let mut set = Set::default();
        for &c in bytes {
            set.0[usize::from(c >> 6)] |= 1 << (c & 63);
        }
        set
    }

    fn from_fn(f: impl Fn(u8) -> bool) -> Set {
        let mut set = Set::default();
        for c in 0..=255 {
            set.0[usize::from(c >> 6)] |= u64::from(f(c)) << (c & 63);
        }
        set
    }

    #[inline]
    fn has(self, c: u8) -> bool {
        (self.0[usize::from(c >> 6)] >> (c & 63)) & 1 != 0
    }

    fn or(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] | other.0[i]))
    }

    fn and(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] & other.0[i]))
    }

    fn less(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] & !other.0[i]))
    }

    fn len(self) -> u32 {
        self.0.iter().map(|bits| bits.count_ones()).sum()
    }

    /// The bytes that the one-character instruction at `x` takes when they
    /// are whole characters.
    fn of_char(prog: Reader, x: usize) -> Set {
        let bits = |at: usize| Set(std::array::from_fn(|i| {
            u64::from(prog.u32(at + 8 * i)) | (u64::from(prog.u32(at + 8 * i + 4)) << 32)
        }));
        match prog.u8(x) {
            OP_EXACT1 => Set::of(&[prog.u8(x + 1)]),
            OP_CCLASS | OP_CCLASS_MIX => bits(x + 1),
            OP_CCLASS_NOT | OP_CCLASS_MIX_NOT => Set(bits(x + 1).0.map(|bits| !bits)),
            OP_ANYCHAR => Set::ALL.less(Set::of(b"\n")),
            OP_ASCII_WORD | OP_WORD => Set::WORD,
            OP_NOT_ASCII_WORD | OP_NOT_WORD => Set::ALL.less(Set::WORD),
            OP_ANYCHAR_ML | OP_CCLASS_MB_NOT => Set::ALL,
            _ => Set::default(),
        }
    }
}

/// A place in the program: an instruction and an offset into its literal.
type Place = (usize, usize);

/// What comes after a byte: the code at a place, or one of some bytes.
enum Next {
    At(Place),
    Bytes(Set),
}

/// The first two bytes of a character that is not ASCII.
fn utf8_head(code: u32) -> (u8, u8) {
    let part = |shift: u32| (code >> shift) as u8;
    match code {
        0..0x800 => (0xc0 | part(6), 0x80 | part(0) & 0x3f),
        0x800..0x10000 => (0xe0 | part(12), 0x80 | part(6) & 0x3f),
        _ => (0xf0 | part(18), 0x80 | part(12) & 0x3f),
    }
}

/// Calls `found` with the bytes that the code at `from` can take first, a
/// set at a time, and what comes after them. False if the code can match
/// without a byte, or `left` instructions do not tell.
fn first_bytes(
    reg: &Regex, from: Place, left: &mut usize, todo: &mut Vec<Place>, mut found: impl FnMut(Set, Next),
) -> bool {
    let prog = Reader { p: &reg.program };
    todo.clear();
    todo.push(from);
    while let Some((p, i)) = todo.pop() {
        if *left == 0 {
            return false;
        }
        *left -= 1;
        let op = prog.u8(p);
        match op {
            OP_EXACT1..=OP_EXACTMBN => {
                let (skip, n) = exact_len(prog, op, p + 1);
                let at = p + 1 + skip;
                found(Set::of(&[prog.u8(at + i)]), Next::At(if i + 1 < n { (p, i + 1) } else { (at + n, 0) }));
            }
            OP_EXACTN_IC => {
                let n = prog.u32(p + 1) as usize;
                let b = prog.u8(p + 5 + i);
                let next = if i + 1 < n { (p, i + 1) } else { (p + 5 + n, 0) };
                found(Set::of(&[b.to_ascii_lowercase(), b.to_ascii_uppercase()]), Next::At(next));
                // Other characters may fold to one or more of these.
                found(Set::WIDE, Next::Bytes(Set::ALL));
            }
            OP_MEMORY_START | OP_MEMORY_START_PUSH | OP_MEMORY_END | OP_MEMORY_END_PUSH => {
                todo.push((p + SIZE_OP_MEMORY_START as usize, 0));
            }
            OP_WORD_BOUND | OP_NOT_WORD_BOUND | OP_ASCII_WORD_BOUND | OP_NOT_ASCII_WORD_BOUND | OP_BEGIN_LINE
            | OP_PUSH_STOP_BT | OP_POP_STOP_BT => todo.push((p + 1, 0)),
            OP_JUMP => todo.push((target(p + 5, prog.i32(p + 1)), 0)),
            OP_PUSH | OP_PUSH_IF_PEEK_NEXT => {
                let x = p + 5 + usize::from(op == OP_PUSH_IF_PEEK_NEXT);
                todo.push((target(x, prog.i32(p + 1)), 0));
                todo.push((x, 0));
            }
            // What must not match here does not tell the bytes that can.
            OP_PUSH_POS_NOT => todo.push((target(p + 5, prog.i32(p + 1)), 0)),
            OP_PUSH_LOOK_BEHIND_NOT => todo.push((target(p + SIZE_OP_PUSH_LOOK_BEHIND_NOT as usize, prog.i32(p + 1)), 0)),
            OP_REPEAT | OP_REPEAT_NG => {
                if reg.repeat_range[prog.i16(p + 1) as usize].lower <= 0 {
                    todo.push((target(p + 7, prog.i32(p + 3)), 0));
                }
                todo.push((p + 7, 0));
            }
            _ => {
                let Some(n) = char_op_len(prog, op, p + 1) else { return false };
                let next = (p + 1 + n, 0);
                let set = Set::of_char(prog, p);
                if !reg.enc.is_utf8() {
                    found(set, Next::At(next));
                    continue;
                }
                found(Set([set.0[0], set.0[1], 0, 0]), Next::At(next));
                let ranges = match op {
                    OP_CCLASS | OP_ASCII_WORD => {
                        found(Set([0, 0, set.0[2], set.0[3]]), Next::Bytes(Set::ALL));
                        continue;
                    }
                    OP_CCLASS_MB => p + 1,
                    OP_CCLASS_MIX => p + 1 + SIZE_BITSET as usize,
                    _ => {
                        found(Set::WIDE, Next::Bytes(Set::ALL));
                        continue;
                    }
                };
                for i in 0..prog.u32(ranges + 4) as usize {
                    let (low, high) = (prog.u32(ranges + 8 + 8 * i), prog.u32(ranges + 12 + 8 * i));
                    let (low, high) = (utf8_head(low.max(0x80)), utf8_head(high.min(0x10ffff)));
                    for lead in low.0..=high.0 {
                        let from = if lead == low.0 { low.1 } else { 0x80 };
                        let to = if lead == high.0 { high.1 } else { 0xbf };
                        found(Set::of(&[lead]), Next::Bytes(Set::from_fn(|c| (from..=to).contains(&c))));
                    }
                }
            }
        }
    }
    true
}

/// The first two bytes of the matches, in four groups: a match can start
/// with the bytes a, b only if `table[a] & (table[b] >> 4)` is not zero. None
/// if that would not rule out much.
pub(crate) fn pairs(reg: &Regex) -> Option<Box<SearchTable>> {
    if !(reg.enc.is_utf8() || reg.enc.is_single_byte()) || !reg.enc.is_ascii_compatible() {
        return None;
    }
    let mut left = 2 * reg.program.len() + 64;
    let mut todo = vec![];
    let mut firsts = vec![];
    if !first_bytes(reg, (0, 0), &mut left, &mut todo, |set, next| firsts.push((set, next))) {
        return None;
    }
    // The bytes that can follow each byte.
    let mut follow = vec![Set::default(); 256];
    for (first, next) in firsts {
        let second = match next {
            Next::Bytes(set) => set,
            Next::At(at) => {
                let mut second = Set::default();
                let known = first_bytes(reg, at, &mut left, &mut todo, |set, _| second = second.or(set));
                if known { second } else { Set::ALL }
            }
        };
        for (i, mut bits) in first.0.into_iter().enumerate() {
            while bits != 0 {
                let c = 64 * i + bits.trailing_zeros() as usize;
                follow[c] = follow[c].or(second);
                bits &= bits - 1;
            }
        }
    }
    if reg.enc.is_utf8() {
        // A character does not start with a trailing byte.
        follow[0x80..0xc0].fill(Set::default());
    }
    let mut groups: Vec<Group> = vec![];
    for (c, &second) in follow.iter().enumerate().filter(|(_, set)| **set != Set::default()) {
        let first = Set::of(&[c as u8]);
        match groups.iter_mut().find(|g| g.1 == second) {
            Some(g) => g.0 = g.0.or(first),
            None => groups.push((first, second)),
        }
        if groups.len() > 8 {
            join_closest(&mut groups);
        }
    }
    while groups.len() > 4 {
        join_closest(&mut groups);
    }
    let table: [u8; 256] = std::array::from_fn(|c| {
        let bits = |g: &Group| u8::from(g.0.has(c as u8)) | (u8::from(g.1.has(c as u8)) << 4);
        groups.iter().enumerate().map(|(i, g)| bits(g) << i).sum()
    });
    let ascii = &table[..128];
    let starts = ascii.iter().filter(|&&a| a & 15 != 0).count();
    let both = ascii.iter().map(|&a| ascii.iter().filter(|&&b| a & (b >> 4) != 0).count()).sum::<usize>();
    (both <= starts * 32).then(|| Box::new(SearchTable::Pairs(table)))
}

/// First bytes and the bytes that can follow them.
type Group = (Set, Set);

/// Joins the two of `groups` that add the fewest pairs of bytes.
fn join_closest(groups: &mut Vec<Group>) {
    let join = |i: usize, j: usize| (groups[i].0.or(groups[j].0), groups[i].1.or(groups[j].1));
    let size = |g: Group| (g.0.len() * g.1.len()) as i32;
    let cost = |&(i, j): &(usize, usize)| size(join(i, j)) - size(groups[i]) - size(groups[j]);
    let all = (1..groups.len()).flat_map(|j| (0..j).map(move |i| (i, j)));
    let (i, j) = all.min_by_key(cost).expect("fewer than two groups");
    groups[i] = join(i, j);
    groups.swap_remove(j);
}

/// Where the next match can start before `range` by the table of `pairs`.
#[inline(never)]
pub(crate) fn find_pair(table: &[u8; 256], sb: &[u8], s: usize, range: usize) -> Option<usize> {
    if s >= range {
        return None;
    }
    let last = range.min(sb.len() - 1);
    let bits = |c: u8| table[usize::from(c)];
    let mut a = bits(sb[s]);
    let mut at = s;
    for bytes in sb[s + 1..=last].chunks_exact(8) {
        let (mut b, mut any) = (a, 0);
        for &c in bytes {
            let next = bits(c);
            any |= b & (next >> 4);
            b = next;
        }
        if any != 0 {
            break;
        }
        a = b;
        at += 8;
    }
    for &c in &sb[at + 1..=last] {
        let b = bits(c);
        if a & (b >> 4) != 0 {
            return Some(at);
        }
        a = b;
        at += 1;
    }
    (range == sb.len() && a & 15 != 0).then_some(last)
}

/// Adds to `set` the bytes that the code at `p` can start with, all that are
/// not ASCII for any of them in UTF-8. The end of the string is left out.
/// False if they are not known, or not found in `fuel` instructions, or if
/// they are past the end of an atomic group that the loop is in: it stops as
/// soon as the group can end, whatever follows. `depth` groups begin after it.
fn starts(prog: Reader, mut p: usize, utf8: bool, mut depth: u32, fuel: &mut u32, set: &mut Set) -> bool {
    while *fuel > 0 {
        *fuel -= 1;
        let op = prog.u8(p);
        let bytes = match op {
            OP_MEMORY_START | OP_MEMORY_START_PUSH | OP_MEMORY_END | OP_MEMORY_END_PUSH => {
                p += SIZE_OP_MEMORY_START as usize;
                continue;
            }
            OP_JUMP => {
                p = target(p + 5, prog.i32(p + 1));
                continue;
            }
            OP_PUSH | OP_PUSH_IF_PEEK_NEXT => {
                let next = p + 5 + usize::from(op == OP_PUSH_IF_PEEK_NEXT);
                if !starts(prog, target(next, prog.i32(p + 1)), utf8, depth, fuel, set) {
                    return false;
                }
                p = next;
                continue;
            }
            OP_BEGIN_LINE | OP_WORD_BOUND | OP_NOT_WORD_BOUND | OP_ASCII_WORD_BOUND | OP_NOT_ASCII_WORD_BOUND => {
                p += 1;
                continue;
            }
            OP_PUSH_STOP_BT => {
                depth += 1;
                p += 1;
                continue;
            }
            OP_POP_STOP_BT if depth > 0 => {
                depth -= 1;
                p += 1;
                continue;
            }
            OP_EXACT1..=OP_EXACTMBN => Set::of(&[prog.u8(p + 1 + exact_len(prog, op, p + 1).0)]),
            OP_EXACTN_IC => {
                let c = prog.u8(p + 5);
                Set::of(&[c.to_ascii_lowercase(), c.to_ascii_uppercase()]).or(Set::WIDE)
            }
            OP_END_BUF => Set::default(),
            OP_SEMI_END_BUF | OP_END_LINE => Set::of(b"\n"),
            OP_CCLASS | OP_ASCII_WORD => Set::of_char(prog, p),
            _ if char_op_len(prog, op, p + 1).is_some() => {
                Set::of_char(prog, p).or(if utf8 { Set::WIDE } else { Set::default() })
            }
            _ => return false,
        };
        *set = set.or(bytes);
        if utf8 && set.and(Set::WIDE) != Set::default() {
            *set = set.or(Set::WIDE);
        }
        return true;
    }
    false
}

/// What a loop at `pc` over X or alternatives with X can run over: X*?, or
/// `pc: PUSH exit; PUSH other; ..; X; JUMP pc; exit:`.
struct Skip {
    pc: u32,
    /// The bytes that only X takes.
    only: Set,
    /// Those that what follows the loop may take too.
    shared: Set,
}

impl Default for Skip {
    fn default() -> Self {
        Skip { pc: u32::MAX, only: Set::default(), shared: Set::default() }
    }
}

impl Skip {
    #[inline(never)]
    fn new(prog: Reader, pc: usize, body: usize, other: usize, utf8: bool) -> Skip {
        let none = Skip { pc: pc as u32, ..Skip::default() };
        let one = |x: usize, end: usize| char_op_len(prog, prog.u8(x), x + 1).is_some_and(|n| x + 1 + n == end);
        let mut after = Set::default();
        let mut fuel = 32;
        if other < pc {
            // X*? is `JUMP pc; other: X; pc: PUSH other`.
            return if one(other, pc) && starts(prog, body, utf8, 0, &mut fuel, &mut after) {
                Skip { only: whole(prog, other, utf8).less(after), ..none }
            } else {
                none
            };
        }
        let back = other - SIZE_OP_JUMP as usize;
        if back < body || prog.u8(back) != OP_JUMP || target(other, prog.i32(back + 1)) != pc {
            return none;
        }
        let mut rest = Set::default();
        let mut only = None;
        let mut p = body;
        loop {
            let (x, next) = if prog.u8(p) == OP_PUSH { (p + 5, target(p + 5, prog.i32(p + 1))) } else { (p, other) };
            // Each alternative but the last jumps to the end of the loop.
            let end = next - SIZE_OP_JUMP as usize;
            if next <= x || next > other || end < x || prog.u8(end) != OP_JUMP
                || ![back, pc].contains(&target(next, prog.i32(end + 1)))
            {
                return none;
            }
            if only.is_none() && one(x, end) {
                only = Some(whole(prog, x, utf8));
            } else if !starts(prog, x, utf8, 0, &mut fuel, &mut rest) {
                return none;
            }
            if next == other {
                break;
            }
            p = next;
        }
        let only = only.unwrap_or_default().less(rest);
        if !starts(prog, other, utf8, 0, &mut fuel, &mut after) {
            after = Set::ALL;
        }
        Skip { only: only.less(after), shared: only.and(after), ..none }
    }
}

/// The bytes of the characters that the instruction at `x` takes, without
/// those that are not ASCII if it takes only some of them.
fn whole(prog: Reader, x: usize, utf8: bool) -> Set {
    let set = Set::of_char(prog, x);
    let all = matches!(prog.u8(x), OP_ANYCHAR | OP_ANYCHAR_ML | OP_CCLASS_NOT | OP_NOT_ASCII_WORD)
        && set.and(Set::WIDE) == Set::WIDE;
    if utf8 && !all { set.less(Set::WIDE) } else { set }
}

/// Where a loop goes on when it stops, and the byte that must follow.
#[inline]
fn loop_exit(prog: Reader, pc: usize) -> (usize, Option<u8>) {
    match prog.u8(pc) {
        OP_ANYCHAR_STAR | OP_ANYCHAR_ML_STAR => (pc + 1, None),
        OP_ANYCHAR_STAR_PEEK_NEXT | OP_ANYCHAR_ML_STAR_PEEK_NEXT => (pc + 2, Some(prog.u8(pc + 1))),
        OP_PUSH_IF_PEEK_NEXT => (target(pc + 6, prog.i32(pc + 1)), Some(prog.u8(pc + 5))),
        OP_REPEAT => (target(pc + 7, prog.i32(pc + 3)), None),
        _ => {
            let end = target(pc + 5, prog.i32(pc + 1));
            let mut p = end;
            while matches!(prog.u8(p), OP_MEMORY_START | OP_MEMORY_START_PUSH | OP_MEMORY_END | OP_MEMORY_END_PUSH) {
                p += SIZE_OP_MEMORY_START as usize;
            }
            (end, literal(prog, p).map(|text| text[0]))
        }
    }
}

/// Match at `start` only. The region is cleared unless there is a match.
#[inline]
pub(crate) fn run(reg: &Regex, sb: &[u8], start: usize, region: &mut Option<Region<'_>>, work: &mut Work) -> Outcome {
    let r = if reg.enc.is_utf8() {
        execute::<true>(reg, sb, start, region, work)
    } else {
        execute::<false>(reg, sb, start, region, work)
    };
    if let (Some(region), Outcome::Mismatch | Outcome::GiveUp) = (region, &r) {
        if reg.num_mem > 0 {
            region.clear();
        }
    }
    r
}

fn execute<const UTF8: bool>(
    reg: &Regex, sb: &[u8], start: usize, region: &mut Option<Region<'_>>, work: &mut Work,
) -> Outcome {
    if sb.len() > i32::MAX as usize {
        return Outcome::GiveUp;
    }
    let prog = Reader { p: &reg.program };
    let max_steps = (4 * reg.alternatives as usize).clamp(work.limit, 16 * work.limit);
    let Work { steps: total, fails, lead, gpos, skip, stack, .. } = work;
    *lead = start;
    let mut bad = false;
    let mut sp = 0;
    let mut p = 0;
    let mut s = start;
    let mut steps = 0;
    if let Some(r) = region {
        if reg.num_mem > 0 {
            r.clear();
        }
    }

    macro_rules! push {
        ($e:expr) => {{
            if sp == STACK {
                *total += steps;
                return Outcome::GiveUp;
            }
            stack[sp] = $e;
            sp += 1;
        }};
    }

    loop {
        steps += 1;
        if steps > max_steps || (UTF8 && bad) {
            *total += steps;
            return Outcome::GiveUp;
        }
        let pc = p;
        let op = prog.u8(p);
        p += 1;
        let ok = match op {
            OP_END => {
                if let Some(r) = region {
                    for i in 1..=reg.num_mem as usize {
                        if r.end[i] == ONIG_REGION_NOTPOS {
                            r.beg[i] = ONIG_REGION_NOTPOS;
                        }
                    }
                    r.beg[0] = start as Pos;
                    r.end[0] = s as Pos;
                }
                *total += steps;
                return Outcome::Match(s);
            }
            OP_EXACT1 => {
                let ok = sb.get(s) == Some(&prog.u8(p));
                p += 1;
                s += 1;
                ok
            }
            OP_EXACT2..=OP_EXACTMBN => {
                let (skip, n) = exact_len(prog, op, p);
                p += skip;
                let ok = sb[s..].starts_with(prog.bytes(p, n));
                p += n;
                s += n;
                ok
            }
            OP_EXACT1_IC | OP_EXACTN_IC => {
                let n = if op == OP_EXACTN_IC {
                    p += 4;
                    prog.u32(p - 4) as usize
                } else {
                    1
                };
                let text = &sb[s..sb.len().min(s + n)];
                let pat = prog.bytes(p, n);
                p += n;
                if text.is_ascii() {
                    s += n;
                    text.eq_ignore_ascii_case(pat)
                } else if UTF8 && op == OP_EXACTN_IC {
                    crate::unicode::match_fold(pat, sb, s).map(|(_, next)| s = next).is_some()
                } else {
                    *total += steps;
                    return Outcome::GiveUp;
                }
            }
            OP_WORD_BOUND | OP_NOT_WORD_BOUND | OP_ASCII_WORD_BOUND | OP_NOT_ASCII_WORD_BOUND => {
                let ascii = matches!(op, OP_ASCII_WORD_BOUND | OP_NOT_ASCII_WORD_BOUND);
                let (before, after) = words_around::<UTF8>(sb, s, ascii, &mut bad);
                if bad {
                    *total += steps;
                    return Outcome::GiveUp;
                }
                (before != after) == matches!(op, OP_WORD_BOUND | OP_ASCII_WORD_BOUND)
            }
            OP_CCLASS | OP_CCLASS_NOT if !UTF8 || sb.get(s).is_none_or(u8::is_ascii) => {
                let ok = sb.get(s).is_some_and(|&c| prog.bitset_at(p, c) == (op == OP_CCLASS));
                p += SIZE_BITSET as usize;
                s += 1;
                ok
            }
            OP_BEGIN_BUF => s == 0,
            OP_BEGIN_POSITION => s as Pos == *gpos,
            OP_END_BUF => s == sb.len(),
            OP_BEGIN_LINE => s == 0 || (sb[s - 1] == b'\n' && s != sb.len()),
            OP_END_LINE => sb.get(s).is_none_or(|&c| c == b'\n'),
            OP_SEMI_END_BUF => matches!(sb[s..], [] | [b'\n']),
            OP_MEMORY_START | OP_MEMORY_START_PUSH => {
                if let Some(r) = region {
                    let group = prog.i16(p) as u16;
                    let i = usize::from(group);
                    if op == OP_MEMORY_START_PUSH && sp > 0 {
                        push!(Entry::Start { group, beg: r.beg[i] as u32, end: r.end[i] as u32 });
                    }
                    r.beg[i] = s as Pos;
                    r.end[i] = ONIG_REGION_NOTPOS;
                }
                p += SIZE_MEMNUM as usize;
                true
            }
            OP_MEMORY_END | OP_MEMORY_END_PUSH => {
                if let Some(r) = region {
                    let group = prog.i16(p) as u16;
                    let i = usize::from(group);
                    if op == OP_MEMORY_END_PUSH && sp > 0 {
                        push!(Entry::End { group, end: r.end[i] as u32 });
                    }
                    r.end[i] = s as Pos;
                }
                p += SIZE_MEMNUM as usize;
                true
            }
            OP_JUMP => {
                p = target(p + 4, prog.i32(p));
                true
            }
            OP_PUSH_STOP_BT => {
                push!(Entry::Atomic);
                true
            }
            OP_POP_STOP_BT => {
                // Only the captures to restore outlive the group.
                let from = stack[..sp].iter().rposition(|e| matches!(e, Entry::Atomic)).expect("no atomic group");
                let mut to = from;
                for i in from + 1..sp {
                    if matches!(stack[i], Entry::Start { .. } | Entry::End { .. }) && from > 0 {
                        stack[to] = stack[i];
                        to += 1;
                    }
                }
                sp = to;
                true
            }
            OP_ANYCHAR_STAR | OP_ANYCHAR_ML_STAR | OP_ANYCHAR_STAR_PEEK_NEXT | OP_ANYCHAR_ML_STAR_PEEK_NEXT
            | OP_REPEAT | OP_PUSH_IF_PEEK_NEXT | OP_PUSH => {
                if op == OP_PUSH && misses(prog, p + 4, &sb[s..]) {
                    p = target(p + 4, prog.i32(p));
                    *fails += 1;
                    continue;
                }
                let left = (max_steps - steps + 1) * STRIDE;
                let (min, max, n) = match op {
                    OP_ANYCHAR_STAR | OP_ANYCHAR_STAR_PEEK_NEXT | OP_ANYCHAR_ML_STAR | OP_ANYCHAR_ML_STAR_PEEK_NEXT => {
                        let text = &sb[s..];
                        let mut text = &text[..text.len().min(left)];
                        if matches!(op, OP_ANYCHAR_STAR | OP_ANYCHAR_STAR_PEEK_NEXT) {
                            text = &text[..text.iter().position(|&c| c == b'\n').unwrap_or(text.len())];
                        }
                        bad |= UTF8 && std::str::from_utf8(text).is_err();
                        (s, s + text.len(), text.len())
                    }
                    OP_REPEAT => {
                        let r = reg.repeat_range[prog.i16(p) as usize];
                        let (lower, more) = (r.lower as usize, (r.upper - r.lower) as usize);
                        let (min, n) = take::<UTF8>(prog, p + 6, sb, s, left.min(lower), &mut bad);
                        if n < lower {
                            (min + 1, min, n)
                        } else {
                            let (max, m) = take::<UTF8>(prog, p + 6, sb, min, left.min(more), &mut bad);
                            (min, max, n + m)
                        }
                    }
                    _ => match loop_body(prog, pc) {
                        Some(x) => {
                            let (max, n) = take::<UTF8>(prog, x, sb, s, left, &mut bad);
                            if pc as u32 == reg.lead_loop {
                                *lead = max;
                            }
                            (s, max, n)
                        }
                        None => {
                            let x = pc + 5 + usize::from(op == OP_PUSH_IF_PEEK_NEXT);
                            let other = target(x, prog.i32(p));
                            if other < pc || prog.u8(x) == OP_PUSH {
                                if skip.pc != pc as u32 {
                                    *skip = Skip::new(prog, pc, x, other, UTF8);
                                }
                                let text = &sb[s..sb.len().min(s + left)];
                                let count = |from: usize, set: Set| {
                                    text[from..].iter().position(|&c| !set.has(c)).unwrap_or(text.len() - from)
                                };
                                let n = count(0, skip.only);
                                let m = count(n, skip.shared);
                                if n + m > 0 {
                                    steps += (n + m) / STRIDE;
                                    *fails += n + m;
                                    bad = UTF8 && !text[..n + m].is_ascii() && std::str::from_utf8(&text[..n + m]).is_err();
                                    if m > 0 {
                                        push!(Entry::Run { pc: pc as u32, min: (s + n) as u32, max: (s + n + m - 1) as u32 });
                                    }
                                    s += n + m;
                                    p = pc;
                                    continue;
                                }
                            }
                            if !may_start::<UTF8>(prog, x, sb, s, &mut bad) {
                                p = other;
                                *fails += 1;
                            } else {
                                p = x;
                                if may_start::<UTF8>(prog, other, sb, s, &mut bad) {
                                    push!(Entry::Alt { pc: other as u32, s: s as u32 });
                                }
                            }
                            continue;
                        }
                    },
                };
                steps += n / STRIDE;
                if steps > max_steps || bad {
                    *total += steps;
                    return Outcome::GiveUp;
                }
                if max < min {
                    // Fewer than the repeat needs.
                    false
                } else {
                    let (exit, next) = loop_exit(prog, pc);
                    let atomic = prog.u8(exit) == OP_POP_STOP_BT;
                    if atomic || next.is_some() {
                        *fails += n;
                    }
                    if next.is_none() && (atomic || prog.u8(exit) == OP_END_BUF) {
                        s = max;
                        p = exit;
                        true
                    } else {
                        // Stop at the last place that can go on.
                        match last_exit::<UTF8>(sb, min, max, next) {
                            Some(at) => {
                                if at > min {
                                    push!(Entry::Run { pc: pc as u32, min: min as u32, max: at as u32 - 1 });
                                }
                                s = at;
                                p = exit;
                                true
                            }
                            None => false,
                        }
                    }
                }
            }
            _ => {
                let Some(n) = char_op_len(prog, op, p) else {
                    *total += steps;
                    return Outcome::GiveUp;
                };
                p += n;
                step::<UTF8>(prog, pc, sb, s, &mut bad).map(|next| s = next).is_some()
            }
        };
        if UTF8 && bad {
            *total += steps;
            return Outcome::GiveUp;
        }
        if ok {
            continue;
        }
        *fails += 1;
        loop {
            if sp == 0 {
                *total += steps;
                return Outcome::Mismatch;
            }
            sp -= 1;
            match stack[sp] {
                Entry::Alt { pc, s: at } => {
                    p = pc as usize;
                    s = at as usize;
                    break;
                }
                Entry::Run { pc, min, max } => {
                    let (exit, next) = loop_exit(prog, pc as usize);
                    let (min, max) = (min as usize, max as usize);
                    let at = last_exit::<UTF8>(sb, min, max, next);
                    steps += (max - at.unwrap_or(min)) / STRIDE;
                    if let Some(at) = at {
                        if at > min {
                            stack[sp] = Entry::Run { pc, min: min as u32, max: at as u32 - 1 };
                            sp += 1;
                        }
                        s = at;
                        p = exit;
                        break;
                    }
                }
                Entry::Start { group, beg, end } => {
                    if let Some(r) = region {
                        r.beg[usize::from(group)] = beg as i32 as Pos;
                        r.end[usize::from(group)] = end as i32 as Pos;
                    }
                }
                Entry::End { group, end } => {
                    if let Some(r) = region {
                        r.end[usize::from(group)] = end as i32 as Pos;
                    }
                }
                Entry::Atomic => {}
            }
        }
    }
}

#[test]
fn word_set() {
    assert!((0..=255).all(|c| Set::WORD.has(c) == word(c)));
}
