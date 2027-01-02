//! Where in a string a match can be.
//!
//! The first search with a pattern finds out the bytes that a match starts
//! with, and the rarest ones that it has further on. The searches then look for
//! those, a block at a time in loops that LLVM turns into vector instructions,
//! and try to match only where they are.

use std::cmp::Ordering;

use crate::ast::{ANCHOR_BEGIN_BUF, ANCHOR_BEGIN_POSITION, ANCHOR_END_BUF};
use crate::data::*;
use crate::compile::Regex;
use crate::scan::{find_byte, last_other};
use crate::set::Set;
use crate::plan::{CODES, Class, First, KEEP, LEADS, NO_ANCHOR, NO_MAX, NO_WIDE, Op, Plan, Planner, TRAILS};

const SMALL: usize = 8;
const BLOCK: usize = 16;
const LARGE: usize = 64;
/// The ranges of a set, and those if there are many sets. LLVM does worse with
/// loops over an even number.
const RANGES: usize = 7;
const FEW: usize = 3;
/// Another range is worth it for bytes that are more common than this.
const RARE: u32 = 20;
/// The groups of a `Look`. More are joined.
const GROUPS: usize = 16;
/// The groups after they are.
const JOINED: usize = 6;
/// The same until all are known.
const MANY: usize = 64;
/// How far into a string of the pattern the rare bytes can be.
const WINDOW: usize = 64;
/// How many bytes to look at one by one where most can start a match.
const NEAR: usize = 12;
/// The longest text that is looked at byte by byte, for more than one range.
const BRIEF: u8 = 48;
/// How many of the last bytes to look at.
const ENDS: usize = 4;
/// How many `Part`s are kept apart.
const PARTS: usize = 4;
/// The most steps to take to tell those apart, and the most ways to go back
/// from the end.
const PART_STEPS: usize = 1 << 18;
const WAYS: usize = 64;
/// How long the places with the rarest bytes of a text take, where others take
/// one.
const TEXT: f32 = 0.35;
/// The most strings to look for at the start of a match.
const TEXTS: usize = 4;
/// Even what seems rarer may be this common in some strings.
const LEAST: f32 = 0.0005;
/// The same for the bytes that follow an operation.
const WAY_STEPS: usize = 1 << 10;
/// For all the calls, and what each operation that a match may need takes.
const ALL_WAY_STEPS: usize = 1 << 15;
const NEED_STEPS: usize = 32;
/// With more operations those may not be enough.
const MANY_OPS: usize = 1 << 10;
/// In how many places to tell those apart once there is more than one way.
const MIXED: usize = 8;
/// How many starts fail before it is worth a look for what the match needs, and
/// before another one.
const FIRST_FAILS: usize = 8;
const FAILS: usize = 32;
/// How many places with what the match needs can be too far from a start before
/// it is worth a look for the starts alone, and how many of those can fail then.
const MISSES: usize = 8;
const FEW_FAILS: usize = 4;
/// A distance without a bound.
const FAR: usize = u32::MAX as usize;
/// The most links, and how common they can be.
const LINKS: usize = 6;
const LINK: f32 = 0.3;
/// For `scan_by`: not to look at the first bytes alone.
const BOTH: usize = usize::MAX;

/// How common each byte is in text, roughly, in ten thousandths.
const SHARES: [u16; 256] = {
    let mut shares = [0; 256];
    let mut c = 0;
    while c < 256 {
        shares[c] = match c as u8 {
            b' ' => 2000,
            b'e' => 800,
            b't' | b'a' | b'o' | b'i' | b'n' | b's' | b'r' => 500,
            b'l' | b'd' | b'c' | b'u' | b'm' | b'p' | b'f' | b'g' | b'h' => 250,
            b'\n' => 300,
            b'a'..=b'z' => 80,
            b'0'..=b'9' | b'_' | b'.' | b',' | b'"' | b'\'' | b'-' | b'/' | b':' | b'=' | b'(' | b')' => 100,
            b'A'..=b'Z' => 35,
            // Most of the Japanese letters.
            0xe3 => 900,
            0x81..=0x83 => 600,
            0xe4..=0xe9 => 150,
            0x80..=0xbf => 100,
            0xc0.. => 40,
            0x21..=0x7e => 40,
            _ => 5,
        };
        c += 1;
    }
    shares
};

/// How common the bytes before each one are together.
const SUMS: [u32; 257] = {
    let mut sums = [0; 257];
    let mut c = 0;
    while c < 256 {
        sums[c + 1] = sums[c] + SHARES[c] as u32;
        c += 1;
    }
    sums
};

/// How common the ASCII characters are together.
const ASCII: u32 = SUMS[128];

fn shares(set: Set) -> u32 {
    set.ranges().map(|(low, high)| SUMS[usize::from(high) + 1] - SUMS[usize::from(low)]).sum()
}

pub(crate) fn share(set: Set) -> f32 {
    (shares(set) as f32 / 10000.0).min(1.0)
}

/// The letters that characters which are not ASCII fold to, alone or before
/// others, and the first two bytes of those characters.
const FOLDS: [(&[u8], u8, u8); 8] = [
    (b"s", 0xc3, 0x9f),
    (b"i", 0xc4, 0xb0),
    (b"s", 0xc5, 0xbf),
    (b"j", 0xc7, 0xb0),
    (b"ahstwy", 0xe1, 0xba),
    (b"k", 0xe2, 0x84),
    (b"fs", 0xef, 0xac),
    (b"s", 0xf0, 0x9d),
];

/// The last letters of what a character that is not ASCII folds to.
const LASTS: &[u8] = b"fiklst";

/// The bytes by what they come with: small and large letters, digits, marks,
/// spaces and control characters, newlines, and what is not ASCII.
const KINDS: [Set; 7] = [
    Set([0, 0x07ff_fffe_0000_0000, 0, 0]),
    Set([0, 0x0000_0000_07ff_fffe, 0, 0]),
    Set([0x03ff << 48, 0, 0, 0]),
    Set([0xfc00_fffe_0000_0000, 0x7800_0001_f800_0001, 0, 0]),
    Set([0x0000_0001_ffff_fbff, 1 << 63, 0, 0]),
    Set([1 << 10, 0, 0, 0]),
    Set::WIDE,
];

/// How common the bytes of each kind are together.
const KIND_SHARES: [f32; 7] = {
    let mut shares = [0.0; 7];
    let mut c = 0;
    while c < 7 * 256 {
        let (kind, byte) = (c / 256, c % 256);
        if (KINDS[kind].0[byte / 64] >> (byte % 64)) & 1 != 0 {
            shares[kind] += SHARES[byte] as f32;
        }
        c += 1;
    }
    shares
};

/// The kinds of the first, the second and so on byte after one of each kind, in
/// percent, in source code, documents and data.
const NEXT: [[[u8; 7]; 7]; 5] = [
    [[77, 1, 1, 13, 7, 1, 0], [36, 47, 2, 11, 3, 1, 0], [7, 3, 37, 43, 6, 4, 0], [27, 5, 4, 34, 20, 10, 0], [22, 4, 1, 15, 57, 0, 1], [5, 2, 0, 9, 72, 12, 0], [0, 0, 0, 1, 11, 1, 87]],
    [[68, 2, 1, 17, 10, 3, 0], [38, 39, 3, 14, 5, 2, 0], [14, 4, 34, 28, 13, 7, 0], [37, 7, 4, 32, 14, 5, 1], [32, 2, 1, 10, 51, 2, 2], [9, 2, 0, 6, 80, 2, 1], [5, 0, 0, 2, 17, 1, 75]],
    [[62, 3, 1, 18, 12, 3, 0], [38, 33, 3, 16, 8, 2, 0], [19, 5, 26, 27, 17, 8, 0], [44, 5, 4, 27, 15, 3, 1], [37, 3, 1, 9, 44, 2, 3], [16, 2, 0, 8, 72, 1, 1], [11, 0, 0, 3, 23, 1, 62]],
    [[59, 3, 2, 18, 14, 3, 0], [35, 31, 3, 16, 12, 3, 0], [22, 4, 24, 22, 22, 5, 0], [43, 5, 3, 28, 17, 3, 1], [42, 3, 1, 10, 38, 3, 3], [19, 2, 0, 4, 72, 2, 1], [16, 0, 0, 3, 20, 0, 60]],
    [[56, 4, 2, 17, 18, 3, 1], [40, 26, 3, 15, 13, 3, 0], [26, 4, 21, 18, 26, 5, 0], [40, 4, 3, 30, 20, 3, 1], [46, 3, 1, 12, 32, 3, 3], [34, 2, 1, 6, 52, 4, 1], [26, 1, 0, 5, 13, 1, 54]],
];

/// Both cases of `c`.
pub(crate) fn cases(c: u8) -> Set {
    Set::of(&[c.to_ascii_lowercase(), c.to_ascii_uppercase()])
}

/// The first and the second bytes of what is not ASCII and folds to `c` and maybe
/// more.
pub(crate) fn fold_heads(c: u8) -> (Set, Set) {
    let mut heads = (Set::default(), Set::default());
    for (letters, first, second) in FOLDS {
        if letters.contains(&c.to_ascii_lowercase()) {
            heads = (heads.0.or(Set::of(&[first])), heads.1.or(Set::of(&[second])));
        }
    }
    heads
}

/// A set of bytes, and maybe some rare ones besides, that is fast to look for.
#[derive(Clone, Copy, Debug)]
struct Half {
    /// It has the bytes that are in the ranges with these bits set.
    mask: u8,
    ranges: u8,
    /// The first bytes of the ranges, and how far from those the last are. The
    /// unused ones are like the first.
    low: [u8; RANGES],
    width: [u8; RANGES],
}

impl Half {
    /// `share` is how often what is in the set matters.
    fn new(set: Set, most: usize, share: f32) -> Half {
        let least = (RARE as f32 / share.max(0.0001)) as u32;
        let plain = Half::cover(set, most, least);
        if plain.0.ranges == 1 {
            return plain.0;
        }
        // With both cases of the letters, and what else differs by that bit.
        let both = Set(set.0.map(|bits| bits | (bits << 32) | (bits >> 32)));
        let (folded, more) = Half::cover(Set(both.0.map(|bits| bits & (!0 << 32))), most, least / 2);
        let more = 2 * more + shares(both.less(set));
        let cost = |ranges: u8, more: u32| u32::from(ranges) * least + more;
        if cost(folded.ranges, more) < cost(plain.0.ranges, plain.1) { Half { mask: 0x20, ..folded } } else { plain.0 }
    }

    /// The ranges of `set`, no more than `most`, with the bytes in between that
    /// are not more common than `least`, or the rarest if there are more. Also
    /// how common those are.
    fn cover(set: Set, most: usize, least: u32) -> (Half, u32) {
        let mut all = [(0, 0); 128];
        let mut n = 0;
        for range in set.ranges() {
            all[n] = range;
            n += 1;
        }
        let mut more = 0;
        let gap = |a: (u8, u8), b: (u8, u8)| SUMS[usize::from(b.0)] - SUMS[usize::from(a.1) + 1];
        while let Some((gap, i)) = all[..n].windows(2).enumerate().map(|(i, w)| (gap(w[0], w[1]), i)).min() {
            if n <= most && gap > least {
                break;
            }
            more += gap;
            all[i].1 = all[i + 1].1;
            all.copy_within(i + 2..n, i + 1);
            n -= 1;
        }
        let get = |i: usize| if i < n { all[i] } else { all[0] };
        let half = Half {
            mask: 0,
            ranges: n as u8,
            low: std::array::from_fn(|i| get(i).0),
            width: std::array::from_fn(|i| get(i).1 - get(i).0),
        };
        (half, more)
    }

    /// All the bytes that it has.
    fn set(&self) -> Set {
        let ranges = self.low.iter().zip(&self.width).map(|(&low, &width)| Set::range(low, low + width));
        let set = ranges.fold(Set::default(), Set::or);
        if self.mask == 0 { set } else { Set(set.0.map(|bits| bits & (!0 << 32) | ((bits & (!0 << 32)) >> 32))) }
    }

    #[inline(always)]
    fn has<const R: usize>(&self, c: u8) -> bool {
        (0..R).fold(false, |any, i| any | ((c | self.mask).wrapping_sub(self.low[i]) <= self.width[i]))
    }

    /// All the bits of a byte are set where it is.
    #[inline(always)]
    fn hits<const N: usize, const R: usize>(&self, text: &[u8]) -> [u8; N] {
        let text: &[u8; N] = text.first_chunk().unwrap();
        // LLVM has no loop left to make vectors of in a small block, and mixes the ranges up
        // unless each byte has an expression of its own.
        if N <= BLOCK && R > 1 {
            return text.map(|c| {
                let miss = |i: usize| (c | self.mask).wrapping_sub(self.low[i]).saturating_sub(self.width[i]);
                if (0..R).fold(!0, |least, i| miss(i).min(least)) == 0 { !0 } else { 0 }
            });
        }
        let mut hits = [0; N];
        if R == 0 {
            for (hit, &c) in hits.iter_mut().zip(text) {
                *hit = if c == self.low[0] { !0 } else { 0 };
            }
        }
        for i in 0..R {
            for (hit, &c) in hits.iter_mut().zip(text) {
                *hit |= if (c | self.mask).wrapping_sub(self.low[i]) <= self.width[i] { !0 } else { 0 };
            }
        }
        hits
    }
}

/// Two bytes, the rarer one first, or one.
#[derive(Clone, Copy, Debug)]
struct Group {
    /// Where the first is, and the second, which is any byte in the same place
    /// if there is one only.
    at: u8,
    with: u8,
    /// The string can end where the last is.
    open: bool,
    first: Half,
    second: Half,
}

impl Group {
    #[inline(always)]
    fn is_at<const R: usize>(&self, sb: &[u8], i: usize) -> bool {
        self.first.has::<R>(sb[i + usize::from(self.at)]) && self.second.has::<R>(sb[i + usize::from(self.with)])
    }

    /// Whether it may be anywhere from `from` on. That looks at all of the string, and
    /// for the second byte only if `both` is set.
    #[inline]
    fn is_in(&self, sb: &[u8], from: usize, both: bool) -> bool {
        let both = both && self.at != self.with;
        match (if both { self.first.ranges.max(self.second.ranges) } else { self.first.ranges }, both) {
            (0 | 1, false) => self.is_in_by::<1, false>(sb, from),
            (0 | 1, true) => self.is_in_by::<1, true>(sb, from),
            (2 | 3, false) => self.is_in_by::<FEW, false>(sb, from),
            (2 | 3, true) => self.is_in_by::<FEW, true>(sb, from),
            (_, false) => self.is_in_by::<RANGES, false>(sb, from),
            (_, true) => self.is_in_by::<RANGES, true>(sb, from),
        }
    }

    // It has no calls, and so no registers to save.
    #[inline(never)]
    fn is_in_by<const R: usize, const BOTH: bool>(&self, sb: &[u8], from: usize) -> bool {
        let (at, with) = (usize::from(self.at), usize::from(self.with));
        let end = sb.len().saturating_sub(at.max(with)).max(from);
        if end - from >= 4 {
            let text = |at: usize| sb.get(from + at..end + at).unwrap_or_default();
            let (a, b) = (text(at), text(if BOTH { with } else { at }));
            let any = if let (Some(a_end), Some(b_end)) = (a.last_chunk::<BLOCK>(), b.last_chunk::<BLOCK>()) {
                a.chunks_exact(BLOCK).zip(b.chunks_exact(BLOCK)).any(|(a, b)| self.is_in_block::<BLOCK, R, BOTH>(a, b))
                    || self.is_in_block::<BLOCK, R, BOTH>(a_end, b_end)
            } else {
                self.is_at_ends::<8, R, BOTH>(a, b).or_else(|| self.is_at_ends::<4, R, BOTH>(a, b)).unwrap_or(false)
            };
            if any || !self.open {
                return any;
            }
        }
        self.is_near_end(sb, from, end, BOTH)
    }

    /// The same for the last places, where the string can end before the last of the two
    /// bytes, and for all of a shorter string.
    #[inline(never)]
    fn is_near_end(&self, sb: &[u8], from: usize, end: usize, both: bool) -> bool {
        let (at, with) = (usize::from(self.at), usize::from(self.with));
        let has = |half: &Half, i: usize| sb.get(i).is_some_and(|&c| half.has::<RANGES>(c));
        let (first, low) = if at < with { (&self.first, at) } else { (&self.second, with) };
        end - from < 4 && (from..end).any(|i| has(&self.first, i + at) && (!both || has(&self.second, i + with)))
            || self.open && (end + low..sb.len()).any(|i| has(first, i))
    }

    /// `a` is the text from where the first byte can be on, and `b` the same for the
    /// second.
    #[inline(always)]
    fn is_in_block<const N: usize, const R: usize, const BOTH: bool>(&self, a: &[u8], b: &[u8]) -> bool {
        let mut hits = self.first.hits::<N, R>(a);
        if BOTH {
            hits.iter_mut().zip(self.second.hits::<N, R>(b)).for_each(|(a, b)| *a &= b);
        }
        hits.into_iter().fold(0, |any, hit| any | hit) != 0
    }

    /// The same for the first and the last `N` bytes, if there are so many.
    #[inline(always)]
    fn is_at_ends<const N: usize, const R: usize, const BOTH: bool>(&self, a: &[u8], b: &[u8]) -> Option<bool> {
        let (a_end, b_end) = (a.last_chunk::<N>()?, b.last_chunk::<N>()?);
        Some(self.is_in_block::<N, R, BOTH>(a, b) | self.is_in_block::<N, R, BOTH>(a_end, b_end))
    }
}

/// What to look for: one of the groups.
#[derive(Clone, Debug)]
struct Look {
    groups: Box<[Group]>,
    /// Where the last byte that the groups read is.
    reach: u8,
    /// How far from the end of the string a place is at least.
    near: u8,
    /// The most ranges that a set has, or zero if they all have one byte. The
    /// same for the first ones.
    ranges: u8,
    firsts: u8,
    /// How many of the groups have one range at most in each set. They come
    /// first.
    ones: u8,
    /// Any of the groups has two bytes.
    pair: bool,
    /// So few places have the first bytes that they are worth a look alone.
    rare: bool,
    /// So many places have one that the next is likely in a small block.
    dense: bool,
    /// The groups are all in the same places, and every half is one byte, with
    /// the same mask as those of the other groups.
    columns: bool,
    /// If not zero, the only group is the first and the last of so many bytes
    /// in a row that are all in its first set.
    run: u8,
    /// One of these starts there, if there are any.
    texts: Box<[Text]>,
    third: Option<Box<Third>>,
}

/// One more place where each of the groups of a `Look` with `columns` has a byte.
#[derive(Clone, Debug)]
struct Third {
    at: u8,
    mask: u8,
    bytes: Box<[u8]>,
}

/// A string of the data, in either case if `fold` is set.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Text {
    at: u32,
    len: u16,
    fold: bool,
}

/// All the bits of a byte are set where a group is. `R` is the most ranges that
/// the groups have, though the first `ones` have one. It is only about the first
/// bytes unless `PAIR` is set.
#[inline(always)]
fn hits<const N: usize, const R: usize, const PAIR: bool>(groups: &[Group], ones: usize, sb: &[u8]) -> [u8; N] {
    let (mut all, mut groups) = ([0; N], groups);
    if R > 1 && ones > 0 {
        let (few, more) = groups.split_at(ones);
        (all, groups) = (hits::<N, 1, PAIR>(few, 0, sb), more);
    }
    for group in groups {
        let mut hits = group.first.hits::<N, R>(&sb[usize::from(group.at)..]);
        if PAIR {
            let second = group.second.hits::<N, R>(&sb[usize::from(group.with)..]);
            hits.iter_mut().zip(second).for_each(|(a, b)| *a &= b);
        }
        all.iter_mut().zip(hits).for_each(|(a, b)| *a |= b);
    }
    all
}

/// The same for the groups of a `Look` with `columns`, in half the time.
#[inline(always)]
fn hits_in_columns<const N: usize>(groups: &[Group], third: Option<&Third>, sb: &[u8]) -> [u8; N] {
    let mut all = [0; N];
    let Some(one) = groups.first() else { return all };
    let column = |at: u8| sb[usize::from(at)..].first_chunk::<N>().unwrap();
    let (a, b) = (column(one.at), column(one.with));
    if let Some(third) = third {
        let c = column(third.at);
        for (group, &last) in groups.iter().zip(&third.bytes) {
            for i in 0..N {
                let hit = ((a[i] | one.first.mask) == group.first.low[0])
                    & ((b[i] | one.second.mask) == group.second.low[0])
                    & ((c[i] | third.mask) == last);
                all[i] |= if hit { !0 } else { 0 };
            }
        }
        return all;
    }
    for group in groups {
        for i in 0..N {
            let hit = ((a[i] | one.first.mask) == group.first.low[0]) & ((b[i] | one.second.mask) == group.second.low[0]);
            all[i] |= if hit { !0 } else { 0 };
        }
    }
    all
}

/// Whether there are any. LLVM does worse with an integer that is not as large.
#[inline(always)]
fn any<const N: usize>(hits: [u8; N]) -> bool {
    hits.chunks_exact(16).fold(0, |any, hits| any | u128::from_ne_bytes(hits.try_into().unwrap())) != 0
}

/// LLVM makes one instruction of this on x86-64.
#[inline(always)]
fn bits_of_block(hits: &[u8]) -> u64 {
    hits.iter().enumerate().take(BLOCK).fold(0, |bits, (i, &hit)| bits | (u16::from(hit != 0) << i)).into()
}

/// This is not a part of its callers, as LLVM makes other instructions of it there.
#[inline(never)]
fn bits_of_blocks(hits: &[u8]) -> u64 {
    hits.chunks_exact(BLOCK).rev().fold(0, |all, hits| (all << BLOCK) | bits_of_block(hits))
}

/// One bit for each of `hits`. LLVM makes pairwise additions of the second form.
#[inline(always)]
pub(crate) fn bits<const N: usize>(hits: [u8; N]) -> u64 {
    if cfg!(target_arch = "x86_64") && N == BLOCK {
        bits_of_block(&hits)
    } else if cfg!(target_arch = "x86_64") && N == LARGE {
        bits_of_blocks(&hits)
    } else if N == LARGE {
        let a: [u8; 64] = std::array::from_fn(|i| hits[i] & (1 << (i % 8)));
        let b: [u8; 32] = std::array::from_fn(|i| a[2 * i] + a[2 * i + 1]);
        let c: [u8; 16] = std::array::from_fn(|i| b[2 * i] + b[2 * i + 1]);
        u64::from_le_bytes(std::array::from_fn(|i| c[2 * i] + c[2 * i + 1]))
    } else if N == BLOCK {
        let a: [u8; 16] = std::array::from_fn(|i| hits[i] & (1 << (i % 8)));
        let b: [u8; 16] = std::array::from_fn(|i| if i < 8 { a[2 * i] + a[2 * i + 1] } else { 0 });
        let c: [u8; 16] = std::array::from_fn(|i| if i < 8 { b[2 * i] + b[2 * i + 1] } else { 0 });
        let d: [u8; 16] = std::array::from_fn(|i| if i < 8 { c[2 * i] + c[2 * i + 1] } else { 0 });
        u64::from_le_bytes(d[..8].try_into().unwrap())
    } else {
        hits.chunks_exact(8).rev().fold(0, |bits, hits| {
            let hits = u64::from_le_bytes(hits.try_into().unwrap()) & 0x8040_2010_0804_0201;
            (bits << 8) | (hits.wrapping_mul(0x0101_0101_0101_0101) >> 56)
        })
    }
}

/// Where `n` bits of `bits` in a row are set from.
#[inline(always)]
fn starts_of_runs(mut bits: u128, n: usize) -> u64 {
    let mut known = 1;
    while 2 * known <= n {
        bits &= bits >> known;
        known *= 2;
    }
    (bits & (bits >> (n - known))) as u64
}

#[test]
fn runs_start_where_all_bits_follow() {
    let mut bits = 1u128;
    for _ in 0..200 {
        bits = bits.wrapping_mul(0xda94_2042_e4dd_58b5).rotate_left(29) | (bits >> 3);
        for n in 1..=64 {
            let all = (1u128 << n) - 1;
            let expected = (0..64).filter(|i| (bits >> i) & all == all).fold(0, |mask, i| mask | (1 << i));
            assert_eq!(starts_of_runs(bits, n), expected, "{bits:x} {n}");
        }
    }
}

/// What a search looks for in a block. It is no closure, as those do not always become
/// a part of the loop that calls them.
trait Block {
    fn hits<const N: usize>(&self, text: &[u8]) -> [u8; N];

    #[inline(always)]
    fn mask<const N: usize>(&self, sb: &[u8], base: usize) -> u64 {
        bits(self.hits::<N>(&sb[base..]))
    }
}

/// Some of the groups, as for `hits`. Unless `F` is `BOTH`, it is the most ranges that
/// their first sets have, which are worth a look alone in a large block.
struct Groups<'a, const R: usize, const PAIR: bool, const F: usize>(&'a [Group], usize);

impl<const R: usize, const PAIR: bool, const F: usize> Block for Groups<'_, R, PAIR, F> {
    #[inline(always)]
    fn hits<const N: usize>(&self, text: &[u8]) -> [u8; N] {
        if N == LARGE && F != BOTH && !any(hits::<N, F, false>(self.0, if F > 1 { self.1 } else { 0 }, text)) {
            return [0; N];
        }
        hits::<N, R, PAIR>(self.0, self.1, text)
    }
}

/// The groups of a `Look` with `columns`.
struct Columns<'a>(&'a [Group], Option<&'a Third>);

impl Block for Columns<'_> {
    #[inline(always)]
    fn hits<const N: usize>(&self, text: &[u8]) -> [u8; N] {
        hits_in_columns(self.0, self.1.filter(|_| N == LARGE), text)
    }
}

/// As many bytes of a set in a row as the second one tells and one more.
struct Run<const R: usize>(Half, usize);

impl<const R: usize> Block for Run<R> {
    #[inline(always)]
    fn hits<const N: usize>(&self, text: &[u8]) -> [u8; N] {
        self.0.hits::<N, R>(text)
    }

    #[inline(always)]
    fn mask<const N: usize>(&self, sb: &[u8], base: usize) -> u64 {
        let last = self.1;
        let (a, b) = (self.hits::<N>(&sb[base..]), self.hits::<N>(&sb[base + last..]));
        let mut both = a;
        both.iter_mut().zip(b).for_each(|(a, b)| *a &= b);
        if !any(both) {
            return 0;
        }
        // The bytes in between are not looked at if there are more than `N`.
        let between = if last > N { (1 << last) - (1 << N) } else { 0 };
        starts_of_runs(u128::from(bits(a)) | (u128::from(bits(b)) << last) | between, last + 1) & (!0 >> (64 - N))
    }
}

/// The places from `base` to `until`, those that `mask` has a bit for.
#[derive(Clone, Copy, Default)]
struct Hits {
    base: usize,
    until: usize,
    mask: u64,
}

impl Hits {
    /// The first block of `N` places in `from..end`, which is as long at least,
    /// that has any.
    #[inline(always)]
    fn scan<const N: usize>(sb: &[u8], from: usize, end: usize, block: &impl Block) -> Hits {
        let mut at = from;
        while at < end {
            let base = at.min(end - N);
            let mask = block.mask::<N>(sb, base) & (!0 << (at - base));
            at = base + N;
            if mask != 0 {
                return Hits { base, until: at, mask };
            }
        }
        Hits::none(end)
    }

    /// No places before `until`.
    fn none(until: usize) -> Hits {
        Hits { base: until, until, mask: 0 }
    }
}

impl Look {
    /// Whether a group is at `i`, where the string may end before the last byte.
    fn near_end(&self, sb: &[u8], i: usize) -> bool {
        self.groups.iter().any(|group| {
            let has = |half: &Half, at: u8, last: bool| match sb.get(i + usize::from(at)) {
                Some(&c) => half.has::<RANGES>(c),
                None => last && group.open,
            };
            has(&group.first, group.at, group.at > group.with) && has(&group.second, group.with, group.at <= group.with)
        })
    }

    #[inline]
    fn is_text(&self, prog: Reader, sb: &[u8], i: usize) -> bool {
        let is_at = |&Text { at, len, fold }: &Text| {
            let text = prog.bytes(at as usize, usize::from(len));
            sb.get(i..i + text.len()).is_some_and(|s| if fold { s.eq_ignore_ascii_case(text) } else { s == text })
        };
        self.texts.is_empty() || self.texts.iter().any(is_at)
    }

    /// The first place from `from` on. `hits` keeps the next ones for the next
    /// call with a later `from`.
    #[inline]
    fn find(&self, prog: Reader, sb: &[u8], mut from: usize, hits: &mut Hits) -> Option<usize> {
        let end = sb.len().saturating_sub(self.reach.into());
        loop {
            if from < hits.until {
                let mask = hits.mask & (!0 << from.saturating_sub(hits.base));
                if mask != 0 {
                    let at = hits.base + mask.trailing_zeros() as usize;
                    if self.is_text(prog, sb, at) {
                        return Some(at);
                    }
                    from = at + 1;
                    continue;
                }
                from = hits.until;
            }
            if from >= end {
                break;
            }
            *hits = if end >= BLOCK { self.scan(sb, from, end) } else { self.scan_short(sb, from, end) };
        }
        // The groups that do not reach as far, or go past the end.
        let end = from.max(end)..sb.len().saturating_sub(self.near.into());
        if end.is_empty() { None } else { self.find_near_end(sb, end) }
    }

    #[inline(never)]
    fn find_near_end(&self, sb: &[u8], mut places: std::ops::Range<usize>) -> Option<usize> {
        places.find(|&i| self.near_end(sb, i))
    }

    /// The first places in `from..end`, which is short.
    fn scan_short(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        if self.run > 0 {
            return match self.ranges {
                0 | 1 => self.scan_short_run::<1>(sb, from, end),
                2 | 3 => self.scan_short_run::<FEW>(sb, from, end),
                _ => self.scan_short_run::<RANGES>(sb, from, end),
            };
        }
        match (&*self.groups, self.ranges) {
            ([group], 0 | 1) => {
                let at = (from..end).find(|&i| group.is_at::<1>(sb, i));
                at.map_or(Hits::none(end), |i| Hits { base: i, until: i + 1, mask: 1 })
            }
            (_, 0 | 1) => self.scan_short_by::<1>(sb, from, end),
            (_, 2 | 3) => self.scan_short_by::<FEW>(sb, from, end),
            _ => self.scan_short_by::<RANGES>(sb, from, end),
        }
    }

    #[inline(never)]
    fn scan_short_by<const R: usize>(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        if end < SMALL {
            let has = |i: usize| self.groups.iter().any(|group| group.is_at::<R>(sb, i));
            return Hits { base: 0, until: end, mask: (from..end).fold(0, |mask, i| mask | (u64::from(has(i)) << i)) };
        }
        Hits::scan::<SMALL>(sb, from, end, &Groups::<R, true, BOTH>(&self.groups, self.ones.into()))
    }

    fn scan(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        if self.columns {
            return self.scan_columns(sb, from, end);
        }
        if self.run > 0 {
            return match self.ranges {
                0 | 1 => self.scan_run::<1>(sb, from, end),
                2 | 3 => self.scan_run::<FEW>(sb, from, end),
                _ => self.scan_run::<RANGES>(sb, from, end),
            };
        }
        // How many ranges the first sets have if it is worth a look at those alone.
        let firsts = if self.rare && self.pair { usize::from(self.firsts) } else { BOTH };
        match (self.groups.len(), self.ranges, self.pair, firsts) {
            (1, 0 | 1, false, _) => self.scan_by::<1, 1, false, BOTH>(sb, from, end),
            (1, 2 | 3, false, _) => self.scan_by::<1, FEW, false, BOTH>(sb, from, end),
            (1, _, false, _) => self.scan_by::<1, RANGES, false, BOTH>(sb, from, end),
            (1, 0, true, BOTH) => self.scan_by::<1, 0, true, BOTH>(sb, from, end),
            (1, 0, true, _) => self.scan_by::<1, 0, true, 0>(sb, from, end),
            (1, 1, true, BOTH) => self.scan_by::<1, 1, true, BOTH>(sb, from, end),
            (1, 1, true, _) => self.scan_by::<1, 1, true, 1>(sb, from, end),
            (1, 2 | 3, true, 0 | 1) => self.scan_by::<1, FEW, true, 1>(sb, from, end),
            (1, 2 | 3, true, 2 | 3) => self.scan_by::<1, FEW, true, FEW>(sb, from, end),
            (1, 2 | 3, true, _) => self.scan_by::<1, FEW, true, BOTH>(sb, from, end),
            (1, _, true, 0 | 1) => self.scan_by::<1, RANGES, true, 1>(sb, from, end),
            (2, 0 | 1, false, _) => self.scan_by::<2, 1, false, BOTH>(sb, from, end),
            (2, 0, true, BOTH) => self.scan_by::<2, 0, true, BOTH>(sb, from, end),
            (2, 1, true, BOTH) => self.scan_by::<2, 1, true, BOTH>(sb, from, end),
            (2, 0 | 1, true, 0) => self.scan_by::<2, 1, true, 0>(sb, from, end),
            (2, 0 | 1, true, _) => self.scan_by::<2, 1, true, 1>(sb, from, end),
            (2, 2 | 3, true, BOTH) => self.scan_by::<2, FEW, true, BOTH>(sb, from, end),
            (_, 0 | 1, false, _) => self.scan_by::<0, 1, false, BOTH>(sb, from, end),
            (_, 2 | 3, false, _) => self.scan_by::<0, FEW, false, BOTH>(sb, from, end),
            (_, 0, _, BOTH) => self.scan_by::<0, 0, true, BOTH>(sb, from, end),
            (_, 1, _, BOTH) => self.scan_by::<0, 1, true, BOTH>(sb, from, end),
            (_, 0 | 1, _, 0) => self.scan_by::<0, 1, true, 0>(sb, from, end),
            (_, 0 | 1, _, _) => self.scan_by::<0, 1, true, 1>(sb, from, end),
            (_, 2 | 3, _, 0 | 1) => self.scan_by::<0, FEW, true, 1>(sb, from, end),
            (_, 2 | 3, _, 2 | 3) => self.scan_by::<0, FEW, true, FEW>(sb, from, end),
            (_, 2 | 3, _, _) => self.scan_by::<0, FEW, true, BOTH>(sb, from, end),
            _ => self.scan_by::<0, RANGES, true, BOTH>(sb, from, end),
        }
    }

    /// The first block of places in `from..end`, which is `BLOCK` at least,
    /// that has some of the groups. `G` is how many there are, or zero for any.
    #[inline(never)]
    fn scan_by<const G: usize, const R: usize, const PAIR: bool, const F: usize>(
        &self, sb: &[u8], from: usize, end: usize,
    ) -> Hits {
        let copy: [Group; G] = std::array::from_fn(|i| self.groups[i]);
        let groups = if G > 0 { &copy } else { &*self.groups };
        let ones = if G > 0 { 0 } else { self.ones.into() };
        let groups = Groups::<R, PAIR, F>(groups, ones);
        if end < LARGE {
            return Hits::scan::<BLOCK>(sb, from, end, &groups);
        }
        let mut from = from;
        if self.dense && end - from >= BLOCK {
            let mask = groups.mask::<BLOCK>(sb, from);
            if mask != 0 {
                return Hits { base: from, until: from + BLOCK, mask };
            }
            from += BLOCK;
        }
        self.scan_large(sb, from, end, &groups)
    }

    #[inline(never)]
    fn scan_short_run<const R: usize>(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        let half = self.groups[0].first;
        let mut all = 0;
        if let Some(last) = sb.len().checked_sub(BLOCK) {
            for base in (0..sb.len()).step_by(BLOCK).map(|base| base.min(last)) {
                all |= u128::from(bits(half.hits::<BLOCK, R>(&sb[base..]))) << base;
            }
        } else {
            all = (from..sb.len()).fold(0, |all, i| all | (u128::from(half.has::<R>(sb[i])) << i));
        }
        Hits { base: 0, until: end, mask: starts_of_runs(all, self.run.into()) & (!0 << from) }
    }

    #[inline(never)]
    fn scan_run<const R: usize>(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        let run = Run::<R>(self.groups[0].first, usize::from(self.run) - 1);
        if end < LARGE { Hits::scan::<BLOCK>(sb, from, end, &run) } else { Hits::scan::<LARGE>(sb, from, end, &run) }
    }

    #[inline(never)]
    fn scan_columns(&self, sb: &[u8], from: usize, end: usize) -> Hits {
        let columns = Columns(&self.groups, self.third.as_deref());
        if end < LARGE { Hits::scan::<BLOCK>(sb, from, end, &columns) } else { self.scan_large(sb, from, end, &columns) }
    }

    /// The first `LARGE` places in `from..end`, which is as long at least, that have
    /// any.
    #[inline(always)]
    fn scan_large(&self, sb: &[u8], mut from: usize, end: usize, block: &impl Block) -> Hits {
        let long = LARGE + usize::from(self.reach);
        while from < end {
            let base = from.min(end - LARGE);
            let hits = block.hits::<LARGE>(&sb[base..base + long]);
            if any(hits) {
                let mask = bits(hits) & (!0 << (from - base));
                if mask != 0 {
                    return Hits { base, until: base + LARGE, mask };
                }
            }
            from = base + LARGE;
        }
        Hits::none(end)
    }

    /// How long it takes to look at a byte, where trying a start takes one.
    fn cost(&self) -> f32 {
        let n = self.groups.len() as f32;
        let ones = f32::from(self.ones);
        let few = n < 3.0;
        // For one byte of each group.
        let each = |ranges: u8| match ranges {
            0 => 0.0005,
            1 => if few { 0.0006 } else { 0.0008 },
            2 | 3 => if few { 0.0016 } else { 0.0019 },
            _ => 0.004,
        };
        let one = |ranges: u8| ones * each(ranges.min(1)) + (n - ones) * each(ranges);
        match self.ranges {
            _ if self.third.is_some() => 0.0015 + 0.001 * n,
            _ if self.columns => 0.0009 + 0.0007 * n,
            ranges if !self.pair => one(ranges.max(1)),
            // Then most blocks are done with the first byte.
            _ if self.rare && self.firsts < 4 => one(self.firsts) + 0.0001,
            0 => 0.0008 * n,
            ranges => 2.0 * one(ranges),
        }
    }

    fn memsize(&self) -> usize {
        size_of_val(&*self.groups) + size_of_val(&*self.texts) + self.third.as_ref().map_or(0, |third| size_of::<Third>() + third.bytes.len())
    }
}

/// The first four bytes, to look for in what is not worth a block. A way to
/// start has a bit in each byte of the numbers, the first one in the lowest.
#[derive(Clone, Debug)]
struct Brief {
    /// By the low and the high half of a byte.
    low: [u32; 16],
    high: [u32; 16],
    /// Those that the string can end before.
    end: u32,
}

impl Brief {
    /// `before` is set if the first of the bytes is the one before the start.
    fn new(parts: &[Head], before: bool) -> Brief {
        let mut brief = Brief { low: [0; 16], high: [0; 16], end: 0 };
        let mut parts: Vec<&Head> = parts.iter().collect();
        parts.sort_by_key(|part| part.bytes.first().map(|set| set.0));
        let row = |set: Set, high: usize| (set.0[high / 4] >> (high % 4 * 16)) as u16;
        // What is not the same for all the high halves needs more bits.
        let rows = |part: &&Head| {
            let first = part.bytes.first().copied().unwrap_or(Set::ALL);
            let mut rows: Vec<u16> = (0..16).map(|high| row(first, high)).filter(|&row| row != 0).collect();
            rows.sort_unstable();
            rows.dedup();
            rows
        };
        let rows: Vec<Vec<u16>> = parts.iter().map(rows).collect();
        let mut bits: Vec<usize> = rows.iter().map(|rows| rows.len().max(1)).collect();
        while bits.iter().sum::<usize>() > 8 {
            let Some(most) = bits.iter_mut().filter(|n| **n > 1).max() else { break };
            *most -= 1;
        }
        let mut next = 0;
        for (n, part) in parts.iter().enumerate() {
            let bucket = if parts.len() > 8 { n * 8 / parts.len() } else { next };
            next += bits[n];
            let head = usize::from(before);
            let first = part.bytes.first().copied().unwrap_or(Set::ALL);
            let split: [usize; 16] = std::array::from_fn(|high| rows[n].binary_search(&row(first, high)).unwrap_or(0) % bits[n]);
            for more in 0..bits[n] {
                for place in 0..4 {
                    let bit = 1 << (8 * place + bucket + more);
                    let set = match place.checked_sub(head) {
                        None => part.before.unwrap_or(Set::ALL),
                        Some(i) => part.bytes.get(i).copied().unwrap_or(Set::ALL),
                    };
                    for high in (0..16).filter(|&high| place != head || split[high] == more) {
                        let row = row(set, high);
                        brief.high[high] |= if row != 0 { bit } else { 0 };
                        (0..16).filter(|low| (row >> low) & 1 != 0).for_each(|low| brief.low[low] |= bit);
                    }
                    let last = part.bytes.len() - usize::from(part.open && !part.bytes.is_empty());
                    // A character may have fewer bytes than others at `ALL`.
                    if place >= head + last || place > head && set == Set::ALL {
                        brief.end |= bit;
                    }
                }
            }
        }
        brief
    }

    #[inline]
    fn ways(&self, c: u8) -> u32 {
        self.low[usize::from(c & 15)] & self.high[usize::from(c >> 4)]
    }

    /// Whether a match can start with the bytes at `i`, as far as this tells.
    #[inline]
    fn is_at(&self, sb: &[u8], i: usize) -> bool {
        let Some(&[a, b, c, d]) = sb[i..].first_chunk() else { return true };
        self.ways(a) & (self.ways(b) >> 8) & (self.ways(c) >> 16) & (self.ways(d) >> 24) != 0
    }

    /// The same at the beginning of the string, if the first byte is the one
    /// before the start.
    #[inline]
    fn is_at_zero(&self, sb: &[u8]) -> bool {
        let Some(&[b, c, d]) = sb.first_chunk() else { return true };
        (self.ways(b) >> 8) & (self.ways(c) >> 16) & (self.ways(d) >> 24) & 0xff != 0
    }

    #[inline]
    fn find(&self, sb: &[u8], from: usize) -> Option<usize> {
        let mut state = 0;
        for (i, &c) in sb.iter().enumerate().skip(from) {
            state = ((state << 8) | 0xff) & self.ways(c);
            if state >> 24 != 0 {
                return Some(i - 3);
            }
        }
        (0..3).find_map(|i| {
            state = (state << 8) & self.end;
            (state >> 24 != 0).then(|| sb.len() + i - 3)
        })
    }
}

#[derive(Clone, Debug)]
struct Start {
    look: Look,
    /// The first byte is the one before the start.
    before: bool,
    /// What those start with that start only at the beginning of the string.
    begin: Option<Set>,
    /// How many strings have at zero what the look does not tell.
    zero: f32,
    /// A match can start at the end of the string too.
    end: bool,
    /// How long the string is at least if it is better to look for what the
    /// match needs first.
    every: u32,
    /// The first bytes, if it is better to look for those one by one in the
    /// next `NEAR` places, as they are so common, or in a short string.
    near: Option<Box<Set>>,
    common: bool,
    brief: Option<Box<Brief>>,
    /// It is better than the look in a string that is no longer than this.
    brief_to: u8,
    /// It tells much that the look does not.
    sift: bool,
}

impl Start {
    /// Whether a match can start at zero though the look does not tell.
    #[inline]
    fn at_zero(&self, sb: &[u8]) -> bool {
        let mut groups = self.look.groups.iter();
        let known = || self.brief.as_ref().is_none_or(|brief| brief.is_at_zero(sb));
        self.begin.is_some_and(|begin| sb.first().is_none_or(|&c| begin.has(c))) || self.before && known() && groups.any(|group| {
            let (half, at) = if group.at == 0 { (&group.second, group.with) } else { (&group.first, group.at) };
            match at.checked_sub(1).map(|at| sb.get(usize::from(at))) {
                Some(Some(&c)) => half.has::<RANGES>(c),
                Some(None) => group.open,
                None => true,
            }
        })
    }
}

/// How long a string is where it is worth a look first whether there is any place,
/// and where that is for both bytes of the groups.
#[derive(Clone, Copy, Debug)]
struct Glance {
    least: u16,
    most: u16,
    both: u16,
    /// It is a look for what the match needs, not for the start.
    needs: bool,
}

impl Glance {
    const NEVER: Glance = Glance { least: 0, most: 0, both: 0, needs: false };

    /// It comes with how many strings of 20 bytes it turns away. Most short strings have
    /// only one line, which is for a look at the `lines`.
    fn new(look: &Look, lines: bool) -> (Self, f32) {
        let both = look.pair && !look.rare && !lines;
        let (mut share, mut ends) = (0.0, 1.0);
        for group in &look.groups {
            let (first, second) = (self::share(group.first.set()), self::share(group.second.set()));
            share += if both && group.at != group.with { first * second } else { first };
            ends *= if !group.open { 1.0 } else if group.at < group.with { 1.0 - first } else { 1.0 - second };
        }
        // One set of few ranges is done at once. The others take more than `Brief` at first.
        let (least, most) = match look.groups.len() {
            1 if look.firsts <= 3 => (0, 300.0),
            1 | 2 => (18, 128.0),
            3 => (16, 128.0),
            4 => (20, 128.0),
            _ => return (Glance::NEVER, 0.0),
        };
        let both = if !both { u16::MAX } else if look.ranges < 2 { 0 } else { 18 };
        let (most, fails) = if lines { (most, 0.95) } else { ((3.0 / share).min(most), ends * (1.0 - share.min(1.0)).powi(20)) };
        (Glance { least, most: most as u16, both, needs: false }, fails)
    }

    #[inline]
    fn is_for(self, bytes: usize) -> bool {
        (usize::from(self.least)..self.most.into()).contains(&bytes)
    }

    /// Whether there is any place from `from` on.
    #[inline]
    fn finds(self, look: &Look, sb: &[u8], from: usize) -> bool {
        let both = sb.len() >= from + usize::from(self.both);
        look.groups.iter().any(|group| group.is_in(sb, from, both))
    }
}

#[derive(Clone, Debug)]
struct Need {
    look: Look,
    /// How far from the start it is.
    min: u32,
    max: u32,
    /// The bytes that the match can have before it.
    prefix: Set,
    /// What it starts with, if that tells much that the look does not.
    brief: Option<Box<Brief>>,
}

impl Need {
    fn places(&self) -> f32 {
        places(self.min as usize, self.max as usize, self.prefix)
    }

    /// Where it is for a match that starts at `s` or later.
    #[inline]
    fn find(&self, prog: Reader, sb: &[u8], s: usize, hits: &mut Hits) -> Option<usize> {
        self.look.find(prog, sb, s + self.min as usize, hits)
    }
}

/// For a match that ends with the string.
#[derive(Clone, Debug)]
struct Tail {
    /// The last bytes, from the end.
    ends: Box<[Set]>,
    parts: Box<[Part]>,
}

/// Some of the ways that a match can start.
#[derive(Clone, Debug)]
struct Part {
    /// It is at the beginning of the string, or of a line.
    begin: bool,
    line: bool,
    /// All the bytes that the match has.
    used: Set,
    /// How many it has at most.
    max: u32,
}

/// A byte that every match has after those of the links before it.
#[derive(Clone, Copy, Debug)]
struct Link {
    /// The class of the plan that the one before it is in, if that tells much.
    before: u8,
    /// Its class, or `KEEP` if it is `byte`.
    class: u8,
    byte: u8,
}

impl Link {
    fn find(&self, classes: &[Class], sb: &[u8], mut from: usize) -> Option<usize> {
        let class = |i: u8| &classes[usize::from(i)];
        loop {
            let near = sb.len().min(from + WINDOW);
            let text = &sb[from..near];
            let at = match self.class {
                KEEP => text.iter().position(|&c| c == self.byte).or_else(|| find_byte(&sb[near..], self.byte).map(|i| i + near - from)),
                i => text.iter().position(|&c| class(i).bytes.has(c)).or_else(|| class(i).find(sb, near).map(|i| i - from)),
            };
            let at = from + at?;
            if self.before == KEEP || at > 0 && class(self.before).bytes.has(sb[at - 1]) {
                return Some(at);
            }
            from = at + 1;
        }
    }
}

#[derive(Clone, Debug)]
pub(crate) struct Filter {
    glance: Glance,
    start: Option<Start>,
    need: Option<Need>,
    /// For a match that can take long to fail.
    links: Vec<Link>,
    /// The need is so common that it is worth one look at a time, and only when
    /// matches fail.
    common: bool,
    /// A match can take long to fail for want of that.
    slow: bool,
    tail: Option<Box<Tail>>,
    /// That is so only where no line ends before the string, and worth a look
    /// when a match takes long to fail.
    line: bool,
}

/// Until there is one, only what a match starts with is known.
pub(crate) static NO_FILTER: Filter =
    Filter { glance: Glance::NEVER, start: None, need: None, links: Vec::new(), common: false, slow: false, tail: None, line: false };

impl Filter {
    /// Whether no match can start from `from` on, as far as one look at a short string
    /// tells.
    #[inline]
    pub(crate) fn lacks(&self, sb: &[u8], from: usize) -> bool {
        let glance = self.glance;
        if !glance.is_for(sb.len() - from) {
            return false;
        }
        let (look, from) = match (&self.start, &self.need) {
            (_, Some(need)) if glance.needs => (&need.look, from + need.min as usize),
            (Some(start), _) if !(from == 0 && start.at_zero(sb)) => (&start.look, from.saturating_sub(start.before.into())),
            _ => return false,
        };
        !glance.finds(look, sb, from)
    }

    /// Where the first match can start if it is not before `s`, for a match
    /// that ends with the string. None if there is none.
    #[inline]
    pub(crate) fn tail_start(&self, sb: &[u8], s: usize, utf8: bool) -> Option<usize> {
        if self.line || self.tail.is_none() { Some(s) } else { self.tail_of(sb, s, utf8) }
    }

    fn tail_of(&self, sb: &[u8], s: usize, utf8: bool) -> Option<usize> {
        let Some(tail) = &self.tail else { return Some(s) };
        let text = sb.get(s..)?;
        if text.is_empty() && !tail.ends.is_empty() || !text.iter().rev().zip(&tail.ends).all(|(&c, set)| set.has(c)) {
            return None;
        }
        let first = |part: &Part| {
            let low = text.len().saturating_sub(part.max as usize);
            let other = if part.used == Set::ALL { None } else { last_other(part.used, &text[low..]) };
            let at = s + other.map_or(low, |i| low + i + 1);
            // There is no other line if the match has to end with one.
            (!(part.begin && at > 0 || part.line && self.line && at > s)).then_some(at)
        };
        let mut at = if tail.parts.is_empty() { s } else { tail.parts.iter().filter_map(first).min()? };
        while utf8 && at > s && trailing(sb, at) {
            at += 1;
        }
        Some(at)
    }

    /// Whether few bytes can start a match.
    pub(crate) fn rare(&self) -> bool {
        self.start.as_ref().is_some_and(|start| start.look.rare)
    }

    pub(crate) fn memsize(&self) -> usize {
        size_of_val(&*self.links)
            + self.start.as_ref().map_or(0, |start| start.look.memsize())
            + self.start.as_ref().and_then(|start| start.near.as_deref()).map_or(0, size_of_val)
            + self.start.as_ref().and_then(|start| start.brief.as_deref()).map_or(0, size_of_val)
            + self.need.as_ref().map_or(0, |need| need.look.memsize() + need.brief.as_deref().map_or(0, size_of_val))
            + self.tail.as_deref().map_or(0, |tail| size_of_val(tail) + size_of_val(&*tail.ends) + size_of_val(&*tail.parts))
    }
}

#[inline]
fn trailing(sb: &[u8], s: usize) -> bool {
    sb.get(s).is_some_and(|c| c & 0xc0 == 0x80)
}

/// Goes through the places where a match can start.
pub(crate) struct Finder<'a> {
    filter: &'a Filter,
    /// For one without a start.
    head: Option<&'a Class>,
    classes: &'a [Class],
    prog: Reader<'a>,
    sb: &'a [u8],
    utf8: bool,
    /// What the match needs is known to follow the starts before this.
    known: usize,
    /// A line ends where that matters.
    ended: bool,
    /// How many starts can fail until it is worth a look for what the match
    /// needs, and whether it is worth only one then.
    left: usize,
    once: bool,
    /// The last start had a match, and the next one may too. That was so as
    /// often as it was tried.
    lucky: bool,
    trust: bool,
    /// The next starts, and the next of what the match needs.
    hits: Hits,
    needs: Hits,
    /// The places after those of the links.
    links: [u32; LINKS],
}

impl<'a> Finder<'a> {
    /// For the places from `s` on.
    #[inline]
    pub(crate) fn new(reg: &'a Regex, plan: &'a Plan, filter: &'a Filter, sb: &'a [u8], s: usize) -> Self {
        // Trying the starts takes less than another search if there are few.
        let simple = || filter.need.as_ref().is_some_and(|need| need.look.groups.len() == 1);
        let few = |start: &Start| filter.common || sb.len() - s < start.every as usize && !(s == 0 && (filter.slow || simple()) && start.at_zero(sb));
        let known = if filter.need.is_some() && !filter.start.as_ref().is_some_and(few) { 0 } else { usize::MAX };
        Finder {
            filter,
            head: plan.head(),
            classes: &plan.classes,
            prog: Reader { p: &reg.data },
            sb,
            utf8: reg.enc.is_utf8(),
            known,
            ended: false,
            left: if filter.need.is_some() { FIRST_FAILS } else { usize::MAX },
            once: false,
            lucky: false,
            trust: true,
            hits: Hits::default(),
            needs: Hits::default(),
            links: [0; LINKS],
        }
    }

    /// Whether it is not known that what the match needs is there.
    #[inline]
    pub(crate) fn unsure(&self) -> bool {
        self.known == usize::MAX && self.filter.slow || self.filter.line && !self.ended
    }

    /// How many steps to take before a call of `check`. The end of a line is
    /// seldom what is missing, and the steps are lost if it is not.
    #[inline]
    pub(crate) fn first_limit(&self) -> Option<usize> {
        self.unsure().then_some(if self.known == usize::MAX && self.filter.slow && !self.lucky { 16 } else { 256 })
    }

    /// There was a match. Another one after it may be there as well without a
    /// look for what it needs.
    #[inline]
    pub(crate) fn matched(&mut self) {
        if self.known != usize::MAX {
            self.lucky = self.trust && self.filter.start.is_some();
        }
    }

    /// Makes sure of it. Returns where the first match from `s` on can start.
    pub(crate) fn check(&mut self, s: usize) -> Option<usize> {
        if self.filter.line && !self.ended {
            self.ended = true;
            if find_byte(&self.sb[s..], b'\n').is_none() {
                self.filter.tail_of(self.sb, s, self.utf8)?;
            }
        }
        if self.known != usize::MAX {
            return Some(s);
        }
        self.once = self.filter.common;
        if self.filter.need.is_none() || self.once && !self.filter.links.is_empty() {
            return self.linked(s).then_some(s);
        }
        self.look_for_need(s, usize::MAX)
    }

    /// Whether what the match needs is after a start at `s`.
    pub(crate) fn possible(&mut self, s: usize) -> bool {
        self.filter.need.as_ref().is_none_or(|need| need.find(self.prog, self.sb, s, &mut Hits::default()).is_some()) && self.linked(s)
    }

    /// Whether the links are after a start at `s`. If not, no match starts after
    /// it either.
    fn linked(&mut self, mut s: usize) -> bool {
        if self.sb.len() > FAR {
            return true;
        }
        for (link, after) in self.filter.links.iter().zip(&mut self.links) {
            if *after as usize > s {
                // The others were found after this one.
                return true;
            }
            let Some(at) = link.find(self.classes, self.sb, s) else { return false };
            s = at + 1;
            *after = s as u32;
        }
        true
    }

    /// The same as `next` after a start failed.
    #[inline]
    pub(crate) fn next_after(&mut self, mut s: usize) -> Option<usize> {
        if self.known == usize::MAX {
            self.left -= 1;
            if self.left == 0 {
                self.trust &= !self.lucky;
                self.lucky = false;
                let low = self.look_for_need(s, MISSES)?;
                // It tells more where it is far from one to the next.
                self.once = low - s < 4 * LARGE && self.filter.start.as_ref().is_some_and(|start| start.every == u32::MAX);
                s = low;
            }
        }
        self.next(s)
    }

    /// The first place from `s` on where a match can start.
    #[inline]
    pub(crate) fn next(&mut self, mut s: usize) -> Option<usize> {
        loop {
            if s >= self.known {
                if self.once || self.lucky {
                    (self.known, self.left) = (usize::MAX, if self.lucky { 1 } else { FAILS });
                } else {
                    s = self.look_for_need(s, MISSES)?;
                    // There is only one place for it, which most looks would find.
                    if s + 1 == self.known && self.filter.start.as_ref().is_some_and(|start| start.look.dense) {
                        return Some(s);
                    }
                }
            }
            let at = match (&self.filter.start, self.head) {
                (Some(start), _) => self.next_start(start, s)?,
                (_, Some(class)) => class.find(self.sb, s).or(class.end.then_some(self.sb.len()))?,
                _ => s,
            };
            if at < self.known {
                return Some(at);
            }
            s = at;
        }
    }

    /// The first place from `s` on where a match can start for what it needs.
    /// It is not known that this follows after `misses` that no start can have.
    fn look_for_need(&mut self, mut s: usize, mut misses: usize) -> Option<usize> {
        let need = self.filter.need.as_ref()?;
        let mut from = s;
        loop {
            if misses == 0 && self.filter.start.is_some() {
                let fails = if self.filter.common { FAILS } else if self.filter.slow { 1 } else { FEW_FAILS };
                (self.known, self.left) = (usize::MAX, fails);
                return Some(s);
            }
            misses = misses.saturating_sub(1);
            let at = need.find(self.prog, self.sb, from, &mut self.needs)?;
            self.known = at - need.min as usize + 1;
            if need.brief.as_ref().is_some_and(|brief| !brief.is_at(self.sb, at)) {
                from = self.known;
                continue;
            }
            let mut low = if need.max == u32::MAX { s } else { at.saturating_sub(need.max as usize).max(s) };
            while self.utf8 && low > s && trailing(self.sb, low) {
                low -= 1;
            }
            if need.prefix != Set::ALL {
                low = last_other(need.prefix, &self.sb[low..at]).map_or(low, |i| low + i + 1);
            }
            if low < self.known {
                return self.linked(low).then_some(low);
            }
            // The next one is further on, and so are the starts that can have it.
            (s, from) = (low, self.known);
        }
    }

    #[inline]
    fn next_start(&mut self, start: &Start, mut s: usize) -> Option<usize> {
        if s == 0 && start.at_zero(self.sb) {
            return Some(0);
        }
        if let (Some(near), true) = (&start.near, s >= self.hits.until) {
            let text = &self.sb[s.min(self.sb.len())..];
            let n = if text.len() <= BLOCK { text.len() } else if start.common { NEAR } else { 0 };
            if let Some(i) = text[..n].iter().position(|&c| near.has(c)) {
                return Some(s + i);
            }
            s += n;
            if n == text.len() {
                return start.end.then_some(self.sb.len());
            }
        }
        self.look_for_start(start, s)
    }

    fn look_for_start(&mut self, start: &Start, mut s: usize) -> Option<usize> {
        loop {
            s = s.max(start.before.into());
            let before = usize::from(start.before);
            let brief = start.brief.as_deref().filter(|_| self.sb.len() - s.min(self.sb.len()) <= start.brief_to.into() && s >= self.hits.until);
            let (at, sift) = match brief {
                Some(brief) => (brief.find(self.sb, s - before), false),
                None => (start.look.find(self.prog, self.sb, s - before, &mut self.hits), start.sift),
            };
            let at = at.map(|i| i + before);
            match at {
                Some(at) if self.utf8 && trailing(self.sb, at) => s = at + 1,
                Some(at) if sift && start.brief.as_ref().is_some_and(|brief| !brief.is_at(self.sb, at - before)) => s = at + 1,
                None if start.end => return Some(self.sb.len()),
                _ => return at,
            }
        }
    }
}

/// A `Group` before the ranges of its bytes are known.
#[derive(Clone, Copy, PartialEq)]
struct Guess {
    at: usize,
    gap: usize,
    first: Set,
    second: Set,
    open: bool,
    /// Another byte, and where.
    third: Option<(usize, Set)>,
}

impl Guess {
    /// A byte at `at` and the one after it, if that tells anything.
    fn pair(at: usize, first: Set, second: First) -> Guess {
        let all = Set::ALL.less(second.bytes).less(TRAILS) == Set::default();
        Guess { at, gap: usize::from(!all), first, second: second.bytes, open: !all && second.end, third: None }
    }

    /// The rarest of `bytes`, of which the last can be past the end of the string
    /// if `open` is set, and the one that is rarest with it if that tells much.
    fn rarest(bytes: &[Set], open: bool, single: bool) -> Option<Guess> {
        let bytes = &bytes[..bytes.len().min(WINDOW)];
        let mut shares: Vec<f32> = Vec::with_capacity(bytes.len());
        for (i, &set) in bytes.iter().enumerate() {
            let one = |set: Set| set == set.bytes().next().map_or(set, |c| if set.has(c | 0x20) { cases(c) } else { Set::of(&[c]) });
            shares.push(match i.checked_sub(1) {
                Some(before) if set == bytes[before] => shares[before],
                _ if single && !one(set) => 1.0,
                _ => share(set),
            });
        }
        let a = (0..bytes.len()).min_by(|&i, &j| shares[i].total_cmp(&shares[j]))?;
        let with = |b: usize| {
            let (i, j) = (a.min(b), a.max(b));
            if shares[b] == 1.0 { shares[a] } else { together(bytes[i], bytes[j], j - i) }
        };
        let b = (0..bytes.len()).filter(|&b| b != a).min_by(|&i, &j| with(i).total_cmp(&with(j)));
        let Some(b) = b.filter(|&b| shares[b] < 0.8 || open && a + 1 == bytes.len()) else {
            return Some(Guess { at: a, gap: 0, first: bytes[a], second: Set::ALL, open: false, third: None });
        };
        let (a, b) = (a.min(b), a.max(b));
        Some(Guess { at: a, gap: b - a, first: bytes[a], second: bytes[b], open: open && b + 1 == bytes.len(), third: None })
    }

    /// What takes in both.
    fn join(&self, b: &Guess) -> Guess {
        Guess {
            gap: self.gap.min(b.gap),
            first: self.first.or(b.first),
            second: self.second.or(b.second),
            open: self.open || b.open,
            ..*self
        }
    }

    /// How common it is.
    fn share(&self) -> f32 {
        let third = self.third.map_or(1.0, |(_, set)| (4.0 * share(set)).min(1.0));
        third * match self.gap {
            0 => common(self.first).min(1.0),
            gap => together(self.first, self.second, gap),
        }
    }
}

/// How common the bytes of `set` are. The ones that are not ASCII are not what
/// a class is about that has them all.
fn common(set: Set) -> f32 {
    let wide = set.and(Set::WIDE);
    let all = wide.0[2].count_ones() + wide.0[3].count_ones() > 100;
    (shares(set.less(Set::WIDE)) as f32 + shares(wide) as f32 * if all { 0.1 } else { 1.0 }) / ASCII as f32
}

/// How common a byte of `a` is with one of `b` `gap` bytes later.
fn together(a: Set, b: Set, gap: usize) -> f32 {
    let next = &NEXT[gap.min(NEXT.len()) - 1];
    let second: [f32; 7] = std::array::from_fn(|i| shares(b.and(KINDS[i])) as f32 / KIND_SHARES[i]);
    // The letters next to each other are those of words.
    let letter = |set: Set| set.bytes().next().is_some_and(|c| c.is_ascii_alphabetic() && set.less(cases(c)) == Set::default());
    let words = if letter(a) && letter(b) { [2.5, 1.5][gap.min(2) - 1] } else { 1.0 };
    let row = |row: &[u8; 7]| row.iter().zip(second).map(|(&n, share)| (f32::from(n) + 0.3) / 102.0 * share).sum::<f32>();
    KINDS.iter().zip(next).map(|(&kind, next)| (a.and(kind), next)).filter(|&(set, _)| set != Set::default()).map(|(set, next)| common(set) * row(next)).sum::<f32>() * words
}

/// The rarest bytes of a part of the operations.
struct Found {
    guesses: Vec<Guess>,
    /// The first bytes of each, of which the string may have less.
    heads: Vec<Vec<Set>>,
    open: bool,
    /// The strings that those are in, if all of them are.
    texts: Vec<Text>,
    /// How far from the start of the part they are.
    min: usize,
    max: usize,
    /// The bytes before them.
    prefix: Set,
    /// How common they are.
    share: f32,
    /// How long it takes for each byte to look for them and what they start,
    /// where trying a start takes one.
    cost: f32,
}

/// What the needs of a match are chosen by.
#[derive(Clone, Copy)]
struct Wanted<'a> {
    /// Where the lookaheads were, what they start with and what they need.
    looks: &'a [(usize, First, Option<Found>)],
    /// How common the starts are.
    starts: f32,
}

/// How many places a match can start in from `max` to `min` bytes before where
/// it has something, if it can only have bytes of `prefix` before that.
fn places(min: usize, max: usize, prefix: Set) -> f32 {
    if max < FAR { (max - min + 1) as f32 } else { 1.0 / common(Set::ALL.less(prefix)).max(0.001) }
}

impl Wanted<'_> {
    /// How long it takes with the starts that are left to try.
    fn cost(&self, found: &Found) -> f32 {
        // There is one before each at least.
        found.cost + (found.share * (places(found.min, found.max, found.prefix) * self.starts).max(1.0)).min(self.starts)
    }
}

/// The first three bytes of a character that is not ASCII, the last of which is
/// 0x80 if it has two.
fn utf8_bytes(c: u32) -> [u8; 3] {
    let trail = |n: u32| 0x80 | ((c >> n) & 63) as u8;
    match c {
        0..=0x7ff => [0xc0 | (c >> 6) as u8, trail(0), 0x80],
        0x800..=0xffff => [0xe0 | (c >> 12) as u8, trail(6), trail(0)],
        _ => [0xf0 | (c >> 18) as u8, trail(12), trail(6)],
    }
}

/// Somewhere in a match: before the operation at `pc`, of which `taken`
/// characters or bytes are there, and that after up to `trails` more bytes of
/// the last character.
#[derive(Clone, Copy, PartialEq)]
struct Way {
    pc: usize,
    taken: usize,
    trails: u8,
}

fn add_way(ways: &mut Vec<Way>, way: Way) {
    if !ways.contains(&way) {
        ways.push(way);
    }
}

/// One of the ways that a match can start.
struct Head {
    /// The byte before it, if that is known.
    before: Option<Set>,
    bytes: Vec<Set>,
    /// The last of the bytes can be past the end of the string.
    open: bool,
    /// It can be at the end of the string.
    end: bool,
    text: Option<Text>,
}

impl Head {
    fn new(bytes: Vec<Set>) -> Head {
        Head { before: None, bytes, open: false, end: false, text: None }
    }

    /// The places of the guesses are one more than those in the match, as the
    /// byte before it is at zero. `single` leaves out what is not one letter or
    /// byte.
    fn own(&self, single: bool) -> Option<Guess> {
        let at = usize::from(self.before.is_none());
        let bytes: Vec<Set> = self.before.iter().chain(&self.bytes).copied().collect();
        Guess::rarest(&bytes, self.open, single).map(|g| Guess { at: g.at + at, ..g })
    }

    fn near(&self) -> Option<Guess> {
        let second = First { bytes: self.bytes.get(1).copied().unwrap_or(Set::ALL), end: self.open && self.bytes.len() < 3 };
        Some(Guess::pair(1, *self.bytes.first()?, second))
    }

    fn line(&self) -> Guess {
        let second = First { bytes: self.bytes.first().copied().unwrap_or(Set::ALL), end: self.end };
        Guess::pair(0, self.before.unwrap_or(Set::ALL), second)
    }
}

/// What to look for to find any of `guesses`, and how common that is.
fn look(guesses: &[Guess], texts: &[Text]) -> (Look, f32) {
    let cost = |(look, share): &(Look, f32)| share + look.cost();
    let joined = look_by(guesses, texts, false);
    let exact = |g: &Group, guess: &Guess| {
        let (a, b) = if usize::from(g.at) == guess.at { (&g.first, &g.second) } else { (&g.second, &g.first) };
        a.set() == guess.first && (guess.gap == 0 || b.set() == guess.second)
    };
    if joined.0.groups.iter().zip(guesses).all(|(g, guess)| exact(g, guess)) {
        return joined;
    }
    // What is in between may be more common next to the other byte.
    let other = look_by(guesses, texts, true);
    if cost(&other) < cost(&joined) { other } else { joined }
}

/// The same with as few more bytes as the ranges allow if `exact` is set.
fn look_by(guesses: &[Guess], texts: &[Text], exact: bool) -> (Look, f32) {
    let most = if guesses.len() == 1 { RANGES } else { FEW };
    let shares = |g: &Guess| (share(g.first), if g.gap == 0 { 1.0 } else { share(g.second) });
    let same = guesses.iter().all(|g| (g.at, g.gap) == (guesses[0].at, guesses[0].gap));
    let sum = guesses.iter().map(shares).fold((0.0, 0.0), |sum, (a, b)| (sum.0 + a, sum.1 + b));
    let mut all = 0.0;
    let groups = guesses.iter().map(|g| {
        let (a, b) = shares(g);
        let first = Half::new(g.first, most, if exact { RARE as f32 } else { b });
        let second = Half::new(if g.gap == 0 { Set::ALL } else { g.second }, most, if exact { RARE as f32 } else { a });
        all += Guess { first: first.set(), second: second.set(), ..*g }.share();
        let (at, with) = (g.at as u8, (g.at + g.gap) as u8);
        if if same { sum.0 <= sum.1 } else { a <= b } {
            Group { at, with, open: g.open, first, second }
        } else {
            Group { at: with, with: at, open: g.open, first: second, second: first }
        }
    });
    let mut groups: Box<[Group]> = groups.collect();
    let single = |half: &Half| half.ranges == 1 && half.width[0] == 0;
    let singles = groups.iter().all(|g| single(&g.first) && single(&g.second));
    let columns = same && singles && (groups.len() > 2 || groups.len() == 2 && guesses[0].third.is_some());
    if columns {
        let mask = |half: fn(&mut Group) -> &mut Half, groups: &mut [Group]| {
            let mask = groups.iter_mut().fold(0, |mask, g| mask | half(g).mask);
            for g in groups {
                let half = half(g);
                (half.mask, half.low) = (mask, half.low.map(|c| c | mask));
            }
        };
        mask(|g| &mut g.first, &mut groups);
        mask(|g| &mut g.second, &mut groups);
    }
    let third = guesses.first().and_then(|g| g.third).filter(|_| columns).and_then(|(at, _)| {
        let bytes: Option<Vec<Set>> = guesses.iter().map(|g| g.third.map(|third| third.1)).collect();
        let halves: Vec<Half> = bytes?.into_iter().map(|set| Half::new(set, FEW, 1.0)).collect();
        let mask = halves.iter().fold(0, |mask, half| mask | half.mask);
        let bytes = halves.iter().map(|half| half.low[0] | mask).collect();
        halves.iter().all(single).then(|| Box::new(Third { at: at as u8, mask, bytes }))
    });
    let one = |g: &Group| g.first.ranges.max(g.second.ranges) == 1;
    if !columns {
        groups.sort_by_key(|g| !one(g));
    }
    // It takes less to see that a text is not there. More of the same byte often
    // follow.
    let len = texts.iter().map(|text| text.len).min().filter(|_| guesses.iter().any(|g| g.first != g.second || g.gap > 2)).unwrap_or(0);
    all = all * [1.0, TEXT, TEXT / 2.0][usize::from(len.div_ceil(6).min(2))] + if len < 8 { LEAST } else { LEAST / 8.0 };
    let halves = || groups.iter().flat_map(|g| [g.first, g.second]);
    let look = Look {
        reach: groups.iter().map(|g| g.at.max(g.with)).chain(third.as_ref().map(|third| third.at)).max().unwrap_or(0),
        near: groups.iter().map(|g| if g.open { g.at.min(g.with) } else { g.at.max(g.with) }).min().unwrap_or(0),
        ranges: if singles && halves().all(|half| half.mask == 0) { 0 } else { halves().map(|half| half.ranges).max().unwrap_or(0) },
        firsts: if groups.iter().all(|g| single(&g.first) && g.first.mask == 0) { 0 } else { groups.iter().map(|g| g.first.ranges).max().unwrap_or(0) },
        ones: groups.iter().filter(|g| one(g)).count() as u8,
        pair: groups.iter().any(|g| g.at != g.with),
        rare: guesses.iter().map(shares).map(|(a, b)| if same && sum.0 > sum.1 || !same && a > b { b } else { a }).sum::<f32>() < 0.01,
        dense: guesses.iter().map(Guess::share).sum::<f32>() > 0.02,
        columns,
        run: 0,
        groups,
        texts: texts.into(),
        third,
    };
    (look, all)
}

/// Looks for all the bytes of `head` that are in the same set if that is worth
/// it. Returns how common they are.
fn look_for_run(look: &mut Look, head: &[Set]) -> Option<f32> {
    let ([group], Some(&first)) = (&*look.groups, head.first()) else { return None };
    let n = head.iter().take(LARGE).take_while(|&&set| set == first).count();
    // Not if most places have one, or few have even its first byte.
    let share = shares(first.less(Set::WIDE)) as f32 / ASCII as f32;
    let worth = share > 0.02 && share.powi(n as i32) < 0.3;
    if n < 3 || !worth || usize::from(group.at.max(group.with)) >= n {
        return None;
    }
    *look = self::look(&[Guess { at: 0, gap: n - 1, first, second: first, open: false, third: None }], &[]).0;
    look.run = n as u8;
    Some(common(first) * (together(first, first, 1) / common(first)).powi(n as i32 - 1) + LEAST)
}

/// How common the rarest of the first four bytes of a head is where `look` is.
fn left(look: &Look, head: impl Iterator<Item = Set>) -> f32 {
    let known = look.texts.iter().map(|text| text.len.into()).min().unwrap_or(0);
    let left = head.take(4).enumerate().skip(known).map(|(i, set)| {
        if let [group] = &*look.groups {
            let (at, half) = if group.at.abs_diff(i as u8) <= group.with.abs_diff(i as u8) { (group.at, group.first) } else { (group.with, group.second) };
            let (gap, near) = (i.abs_diff(at.into()), half.set());
            if gap > 0 {
                let both = if i < usize::from(at) { together(set, near, gap) } else { together(near, set, gap) };
                return both / common(near).max(0.0001);
            }
        }
        let halves = look.groups.iter().map(|group| match (usize::from(group.at) == i, usize::from(group.with) == i) {
            (true, _) => group.first.set(),
            (_, true) => group.second.set(),
            _ => Set::ALL,
        });
        common(set) / common(halves.fold(Set::default(), Set::or)).max(0.0001)
    });
    left.fold(1.0, f32::min)
}

fn add(a: usize, b: usize) -> usize {
    a.saturating_add(b).min(FAR)
}

impl Planner<'_> {
    pub(crate) fn filter(reg: &Regex, plan: &Plan) -> Filter {
        let mut planner = Planner::resume(reg, plan);
        planner.follow = ALL_WAY_STEPS;
        let once = reg.anchor & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION) != 0;
        let mut start = if once { None } else { planner.start() };
        let mut looks = vec![];
        let simple = !planner.ops.iter().any(|op| matches!(op, Op::Call(_))) && planner.pass_looks(&mut looks).is_some();
        if simple && !once && !looks.is_empty() {
            // What follows a lookahead may tell more than what is in it.
            planner.fuel();
            start = [start, planner.start()].into_iter().flatten().min_by(|a, b| a.1.total_cmp(&b.1));
        }
        let slow = planner.ops.iter().any(|op| match *op {
            Op::Run { next, .. } | Op::Times { next, .. } => next != KEEP,
            Op::Lazy { .. } | Op::Skip { .. } | Op::SkipLast { .. } | Op::Again { .. } => true,
            _ => false,
        });
        // How long it takes for each byte to look for the starts and to try them.
        let each = if slow { 3.0 } else { 1.0 };
        let all = start.as_ref().map_or(each, |(start, share)| each * share + start.look.cost());
        let starts = if once { 0.0 } else { start.as_ref().map_or(1.0, |start| start.1) };
        let need = if simple { planner.need(Wanted { looks: &looks, starts }) } else { None };
        let line = simple && reg.anchor & ANCHOR_END_BUF == 0 && planner.ends_line();
        let tail = if simple && (line || reg.anchor & ANCHOR_END_BUF != 0) { planner.tail() } else { None };
        // One tells no more than the need, if there are not too many ways to that.
        let large = need.is_none() && planner.ops.len() > MANY_OPS;
        let links = if simple && (large || slow && need.is_some()) { planner.links(plan.classes.len() as u8, if large { 1 } else { 2 }) } else { vec![] };
        // How much of that is left if the need is looked for first.
        let less = |need: &Need, share: f32| {
            // What is at a start may be what the need is, too.
            let places = if need.max < LARGE as u32 && need.min == 0 { f32::MAX } else { need.places() };
            1.3 * share + each * (share * (places * starts).min(1.0)).min(starts) + need.look.cost()
        };
        let first = |need: &Need, share: f32| share < 0.1 && less(need, share) < 0.75 * all;
        let rarely = |need: &Need, share: f32| once || first(need, share) || (share < 0.02 && need.max == u32::MAX);
        let need = need.filter(|(need, share)| rarely(need, *share) || *share < 0.3);
        let common = need.as_ref().is_some_and(|(need, share)| !rarely(need, *share));
        // A search for it is worth that for a string of so many bytes.
        let every = need.as_ref().filter(|(need, share)| first(need, *share)).map_or(u32::MAX, |(need, share)| (1.0 / (all - less(need, *share))) as u32);
        let (glance, fails) = start.as_ref().filter(|(start, _)| !start.end).map_or((Glance::NEVER, 0.0), |(start, _)| {
            let lines = start.before && start.look.groups.iter().all(|group| group.at == 0 && group.first.ranges == 1);
            let (glance, fails) = Glance::new(&start.look, lines);
            (glance, (1.0 - start.zero) * fails)
        });
        // The one that turns more strings away, or else the one for more strings.
        let needed = need.as_ref().filter(|_| !once).map(|(need, _)| Glance::new(&need.look, false));
        let less = |needed: Glance| if needed.least > glance.least { fails.min(0.3) } else { 0.0 };
        let needed = needed.filter(|&(needed, more)| more > fails + less(needed) + 0.15);
        let glance = needed.map_or(glance, |(needed, _)| Glance { needs: true, ..needed });
        Filter {
            glance,
            start: start.map(|(start, _)| Start { every, ..start }),
            common,
            slow: slow && need.is_some() || large && !links.is_empty(),
            line: line && tail.is_some(),
            tail: tail.map(Box::new),
            need: need.map(|(need, _)| need),
            links,
        }
    }

    /// The first bytes of the characters of `class` that are not ASCII.
    fn wide_heads(&self, class: &Class, out: &mut Vec<Head>) {
        if !self.utf8 || class.wide == NO_WIDE && class.bytes.and(Set::WIDE) == Set::default() {
            return;
        }
        let Some(ranges) = self.wide_ranges(class) else {
            out.push(Head::new(vec![LEADS, TRAILS]));
            return;
        };
        let n = out.len();
        for (low, high) in ranges {
            let (low, high) = (utf8_bytes(low), utf8_bytes(high));
            for first in low[0]..=high[0] {
                let from = if first == low[0] { low[1] } else { 0x80 };
                let to = if first == high[0] { high[1] } else { 0xbf };
                let third = if first < 0xe0 {
                    Set::ALL
                } else if low[..2] == high[..2] {
                    Set::range(low[2], high[2])
                } else {
                    TRAILS
                };
                let new = [Set::of(&[first]), Set::range(from, to), third];
                match out[n..].iter_mut().find(|head| head.bytes[0] == new[0]) {
                    Some(head) => head.bytes.iter_mut().zip(new).for_each(|(a, b)| *a = a.or(b)),
                    None => out.push(Head::new(new.to_vec())),
                }
            }
        }
        if out.len() - n > 4 {
            let all = out.drain(n..).reduce(|mut all, head| {
                all.bytes.iter_mut().zip(head.bytes).for_each(|(a, b)| *a = a.or(b));
                all
            });
            out.extend(all);
        }
    }

    /// The first bytes of the characters of `class` that are not ASCII, unless
    /// it has too many ranges.
    pub(crate) fn wide_leads(&self, class: &Class) -> Option<Set> {
        let x = class.wide as usize;
        if class.wide >= CODES {
            return None;
        }
        let few = match self.prog.u8(x) {
            CHAR_WIDE | CHAR_WIDE_NOT => self.prog.u32(x + 5) <= 64,
            CHAR_MIX | CHAR_MIX_NOT => self.prog.u32(x + 5 + SIZE_SET) <= 64,
            _ => false,
        };
        let ranges = if few { self.wide_ranges(class)? } else { return None };
        Some(ranges.fold(Set::default(), |set, (low, high)| set.or(Set::range(utf8_bytes(low)[0], utf8_bytes(high)[0]))))
    }

    /// The characters of `class` that are not ASCII, if it has a table of them.
    fn wide_ranges(&self, class: &Class) -> Option<impl Iterator<Item = (u32, u32)>> {
        if class.wide >= CODES {
            return None;
        }
        let x = class.wide as usize;
        let (at, not) = match self.prog.u8(x) {
            CHAR_WIDE => (x + 1, false),
            CHAR_MIX => (x + 1 + SIZE_SET, false),
            CHAR_WIDE_NOT => (x + 1, true),
            CHAR_MIX_NOT => (x + 1 + SIZE_SET, true),
            _ => return None,
        };
        let (prog, n) = (self.prog, self.prog.u32(at + 4) as usize);
        let mut next = 0x80;
        // After the last one is the end of what is between them.
        Some((0..n + usize::from(not)).filter_map(move |i| {
            let (mut low, mut high) = (0x11_0000, 0x11_0000);
            if i < n {
                (low, high) = (prog.u32(at + 8 + 8 * i).max(0x80), prog.u32(at + 12 + 8 * i).min(0x10ffff));
                if low > high {
                    return None;
                }
            }
            if not {
                (low, high) = (std::mem::replace(&mut next, high + 1), low - 1);
            }
            (low <= high).then_some((low, high))
        }))
    }

    /// Adds the bytes that can be in each place from the operation at `i` on, of
    /// which `taken` characters are there, as far as that is known. Returns
    /// whether the string can end before the last one.
    fn follow_bytes(&mut self, i: usize, taken: usize, out: &mut Vec<Set>) -> bool {
        // The first bytes of each way to start are worth it in any case.
        let (least, steps) = (out.len(), self.follow.clamp(4, WAY_STEPS));
        let mut left = steps;
        let open = self.follow_ways(i, taken, out, &mut left);
        self.follow = self.follow.saturating_sub(steps - left);
        // Without the last ones that tell nothing.
        while !open && out.len() > least && out.last().is_some_and(|set| Set::ALL.less(*set).less(Set::WIDE) == Set::default()) {
            out.pop();
        }
        open
    }

    /// The same in no more than `left` steps.
    fn follow_ways(&mut self, i: usize, taken: usize, out: &mut Vec<Set>, left: &mut usize) -> bool {
        let mut most = WINDOW;
        let mut next = vec![Way { pc: i, taken, trails: 0 }];
        let (mut open, mut known) = (false, true);
        while known && !open && out.len() < most {
            // The ways that start here, and then those that they lead to.
            let mut ways = std::mem::take(&mut next);
            let (mut bytes, mut takes, mut at) = (Set::default(), 0, 0);
            while let Some(&way) = ways.get(at) {
                let Way { pc, taken, trails } = way;
                at += 1;
                if ways.len() > WAYS || *left == 0 {
                    return false;
                }
                *left -= 1;
                if trails > 0 {
                    bytes = bytes.or(TRAILS);
                    add_way(&mut next, Way { trails: 0, ..way });
                    add_way(&mut next, Way { trails: trails - 1, ..way });
                    takes += 1;
                    continue;
                }
                let go = Way { pc: pc + 1, taken: 0, trails: 0 };
                let (class, min, max) = match self.ops[pc] {
                    Op::Byte(c) => {
                        bytes = bytes.or(Set::of(&[c]));
                        takes += 1;
                        add_way(&mut next, go);
                        continue;
                    }
                    Op::Text { len, at } | Op::Fold { len, at, .. } => {
                        let text = self.text(at, len);
                        let fold = !matches!(self.ops[pc], Op::Text { .. });
                        takes += 1;
                        if fold && !text.iter().all(|&c| self.folds_alone(c)) {
                            bytes = bytes.or(self.first(pc).bytes);
                            known = false;
                            continue;
                        }
                        let c = text[taken];
                        bytes = bytes.or(if fold { cases(c) } else { Set::of(&[c]) });
                        add_way(&mut next, if taken + 1 < text.len() { Way { taken: taken + 1, ..way } } else { go });
                        continue;
                    }
                    Op::WideFold { .. } | Op::Single(_) => {
                        bytes = bytes.or(self.first(pc).bytes);
                        known = false;
                        continue;
                    }
                    Op::EndText | Op::EndLine | Op::LastLine => {
                        open = true;
                        if self.ops[pc] != Op::EndText {
                            bytes = bytes.or(Set::of(b"\n"));
                            known = false;
                        }
                        continue;
                    }
                    Op::One(class) => (class, 1, 1),
                    Op::Run { class, min, .. } => (class, usize::from(min), FAR),
                    Op::Times { class, min, max: NO_MAX, .. } => (class, usize::from(min), FAR),
                    Op::Times { class, min, max, .. } => (class, usize::from(min), usize::from(max)),
                    Op::Lazy { class, .. } => (class, 0, FAR),
                    Op::Jump(to) | Op::Not(to) | Op::NotBehind { to, .. } | Op::Call(to) | Op::Absent { to, .. } => {
                        add_way(&mut ways, Way { pc: to as usize, ..go });
                        continue;
                    }
                    Op::Alt { to, .. } | Op::Same { to, .. } => {
                        add_way(&mut ways, go);
                        add_way(&mut ways, Way { pc: to as usize, ..go });
                        continue;
                    }
                    Op::Behind(n) => match self.behind(pc + 1, n) {
                        Some(end) => {
                            add_way(&mut ways, Way { pc: end, ..go });
                            continue;
                        }
                        None => return false,
                    },
                    Op::Fail => continue,
                    Op::End | Op::Ref { .. } | Op::RefAt { .. } | Op::Until { .. } | Op::AbsentEnd | Op::Back | Op::NotEnd | Op::Return => return false,
                    Op::Again { .. } | Op::Skip { .. } | Op::SkipLast { .. } | Op::Switch(_) | Op::Open { .. } | Op::Group { .. } | Op::Close { .. } | Op::Atomic | Op::Cut | Op::Look | Op::Begin
                    | Op::BeginLine | Op::BeginPosition | Op::Bound { .. } | Op::Has { .. } | Op::Keep | Op::Mark { .. } | Op::Count(_)
                    | Op::Enter(_) | Op::Leave(_) | Op::Save(_) | Op::Load(_) | Op::Refs(_) | Op::Deeper(_) | Op::Store { .. } | Op::Nest => {
                        add_way(&mut ways, go);
                        continue;
                    }
                };
                if taken >= min {
                    add_way(&mut ways, go);
                }
                if taken < max {
                    let leads = self.leads(class);
                    let more = Way { taken: (taken + 1).min(if max == FAR { min } else { max }), ..way };
                    let wide = self.utf8 && leads.and(LEADS) != Set::default();
                    bytes = bytes.or(leads);
                    takes += 1;
                    if wide {
                        add_way(&mut next, Way { trails: 3, ..more });
                    }
                    if !wide || leads.less(LEADS) != Set::default() {
                        add_way(&mut next, more);
                    }
                }
            }
            if takes > 1 {
                most = most.min(out.len() + MIXED);
            }
            if bytes == Set::default() && !open {
                break;
            }
            out.push(bytes);
        }
        open
    }

    /// The bytes of the text at `at`.
    fn text(&self, at: u32, len: impl Into<usize>) -> &[u8] {
        self.prog.bytes(at as usize, len.into())
    }

    /// The bytes that can be between `anchor` and one of `next`.
    fn before(&self, anchor: u32, next: Set) -> Option<Set> {
        match *self.ops.get(anchor as usize)? {
            Op::BeginLine => Some(Set::of(b"\n")),
            Op::Behind(n @ 1..) => Some(self.lasts(self.behind(anchor as usize + 1, n)? - 1)),
            Op::Bound { class, not: false } => {
                let word = self.class(class).bytes;
                if next.less(word) == Set::default() {
                    Some(Set::ALL.less(word))
                } else if next.and(word.or(Set::WIDE)) == Set::default() {
                    Some(word.or(Set::WIDE))
                } else {
                    None
                }
            }
            _ => None,
        }
    }

    /// Adds the ways that the operation at `i` can start.
    fn head(&mut self, i: usize, out: &mut Vec<Head>) {
        let op = self.ops[i];
        match op {
            Op::Byte(_) | Op::Text { .. } => {
                let mut bytes = vec![];
                let open = self.follow_bytes(i, 0, &mut bytes);
                let text = if let Op::Text { len, at } = op { Some(Text { at, len, fold: false }) } else { None };
                out.push(Head { open, text, ..Head::new(bytes) });
            }
            Op::Fold { len, at, .. } => {
                let s = self.text(at, len);
                let c = s[0];
                let plain = self.plain(s).first().map_or(0, |part| if part.start == 0 { part.end } else { 0 });
                if plain == s.len() {
                    let mut bytes = s.iter().map(|&c| cases(c)).collect();
                    let open = self.follow_bytes(i + 1, 0, &mut bytes);
                    out.push(Head { open, text: Some(Text { at, len, fold: true }), ..Head::new(bytes) });
                    return;
                }
                if plain > 1 {
                    let bytes = s[..plain].iter().map(|&c| cases(c)).collect();
                    out.push(Head { text: Some(Text { at, len: plain as u16, fold: true }), ..Head::new(bytes) });
                    return;
                }
                if self.utf8 {
                    let folds = FOLDS.iter().filter(|fold| fold.0.contains(&c.to_ascii_lowercase()));
                    out.extend(folds.map(|fold| Head::new(vec![Set::of(&[fold.1]), Set::of(&[fold.2])])));
                } else {
                    out.push(Head::new(vec![Set::WIDE, Set::ALL]));
                }
                let mut bytes = vec![cases(c)];
                let mut open = false;
                if let Some(&c) = s.get(1) {
                    bytes.push(cases(c).or(if self.utf8 { fold_heads(c).0 } else { Set::WIDE }));
                } else {
                    open = self.follow_bytes(i + 1, 0, &mut bytes);
                }
                out.push(Head { open, ..Head::new(bytes) });
            }
            Op::One(class) | Op::Run { class, .. } | Op::Times { class, .. } | Op::Lazy { class, .. } => {
                let class = *self.class(class);
                let bytes = if self.utf8 { class.bytes.less(Set::WIDE) } else { class.bytes };
                if bytes != Set::default() {
                    let mut bytes = vec![bytes];
                    let open = self.follow_bytes(i, 1, &mut bytes);
                    out.push(Head { open, ..Head::new(bytes) });
                }
                self.wide_heads(&class, out);
            }
            Op::WideFold { .. } | Op::Single(_) => {
                let bytes = self.first(i).bytes;
                out.push(Head::new(vec![bytes]));
            }
            Op::EndLine | Op::LastLine => out.push(Head { open: true, end: true, ..Head::new(vec![Set::of(b"\n")]) }),
            Op::End => out.push(Head { end: true, ..Head::new(vec![]) }),
            _ => {}
        }
    }

    /// How a match starts, and how common that is.
    fn start(&mut self) -> Option<(Start, f32)> {
        let heads = self.heads();
        if heads.open {
            return None;
        }
        let mut parts: Vec<Head> = vec![];
        let (mut begin, mut end) = (None::<Set>, false);
        for &(i, anchor) in &heads.list {
            let anchor = if heads.mixed { NO_ANCHOR } else { anchor };
            let i = i as usize;
            if self.ops.get(anchor as usize) == Some(&Op::Begin) {
                let mut heads = vec![];
                self.head(i, &mut heads);
                let first = heads.iter().try_fold(Set::default(), |set, head| Some(set.or(*head.bytes.first()?)));
                let first = first.filter(|first| *first != Set::default()).unwrap_or(Set::ALL);
                begin = Some(begin.unwrap_or_default().or(first));
                continue;
            }
            end |= self.ops[i] == Op::EndText;
            let mut new = vec![];
            self.head(i, &mut new);
            for mut part in new {
                let first = part.bytes.first().copied().unwrap_or(Set::ALL);
                part.before = self.before(anchor, first);
                match self.ops.get(anchor as usize) {
                    Some(&Op::Bound { class, not: false }) if part.before.is_none() && !part.bytes.is_empty() => {
                        // What is before a boundary is of the other kind.
                        let word = self.class(class).bytes.less(Set::WIDE);
                        for kind in [word, Set::ALL.less(word).less(Set::WIDE), Set::WIDE] {
                            let first = first.and(kind);
                            if first != Set::default() {
                                let bytes = [&[first], &part.bytes[1..]].concat();
                                parts.push(Head { before: self.before(anchor, first).or(Some(Set::ALL)), bytes, text: None, ..part });
                            }
                        }
                    }
                    _ => parts.push(part),
                }
            }
        }
        if parts.len() > 2 * GROUPS {
            // Only what they start with, once each.
            let mut seen = std::collections::HashSet::new();
            parts.retain_mut(|part| {
                if part.bytes.len() > 4 {
                    part.bytes.truncate(4);
                    part.open = false;
                }
                part.text = None;
                let bytes: Vec<[u64; 4]> = part.before.iter().chain(&part.bytes).map(|set| set.0).collect();
                seen.insert((part.before.is_some(), part.open, part.end, bytes))
            });
        }
        // Each by its own rarest bytes, or by the first ones, or by the one
        // before and the first, or all by the same places.
        let own = |single| parts.iter().map(move |part| part.own(single));
        let near = |most| join(parts.iter().map(Head::near), most);
        let any = parts.iter().any(|part| part.before.is_some());
        let line = |most| if any { join(parts.iter().map(|part| Some(part.line())), most) } else { None };
        let mut all: Vec<Vec<Guess>> = vec![];
        for guesses in [join(own(false), 0), join(own(true), 0), near(JOINED), near(1), line(JOINED), line(1)] {
            all.extend(guesses.filter(|guesses| !all.contains(guesses)));
        }
        all.extend([false, true].into_iter().filter_map(|three| columns(&parts, three)));
        // The strings that they start with, or what is the same in those.
        let shared = |a: Text, b: Text| {
            let same = self.text(a.at, a.len).iter().zip(self.text(b.at, b.len)).take_while(|(a, b)| a == b).count();
            Text { len: if a.fold == b.fold { same as u16 } else { 0 }, ..a }
        };
        let texts: Vec<Text> = parts.iter().map(|part| part.text).collect::<Option<_>>().unwrap_or_default();
        let texts = match texts.iter().copied().reduce(shared) {
            Some(text) if text.len > 2 => vec![text],
            _ if (2..=TEXTS).contains(&texts.len()) && texts.iter().all(|text| text.len > 1) => texts,
            _ => vec![],
        };
        let looks = all.into_iter().filter(|guesses| guesses.len() <= GROUPS).map(|mut guesses| {
            let before = guesses.iter().any(|g| g.at == 0);
            if !before {
                guesses.iter_mut().for_each(|g| (g.at, g.third) = (g.at - 1, g.third.map(|(at, set)| (at - 1, set))));
            }
            let texts = if before { &[][..] } else { &texts };
            let (mut look, mut share) = look(&guesses, texts);
            if look.third.is_none() && guesses.first().is_some_and(|g| g.third.is_some()) {
                guesses.iter_mut().for_each(|g| g.third = None);
                (look, share) = self::look(&guesses, texts);
            }
            (share + look.cost(), share, before, look)
        });
        let (_, mut share, before, mut look) = looks.min_by(|a, b| a.0.total_cmp(&b.0))?;
        if let ([part], false) = (&*parts, before) {
            share = look_for_run(&mut look, &part.bytes[..part.bytes.len() - usize::from(part.open)]).unwrap_or(share);
        }
        let first = parts.iter().try_fold(Set::default(), |set, part| Some(set.or(*part.bytes.first()?)));
        let common = share > 0.1 && first.is_some_and(|first| shares(first).min(10000) as f32 <= 12000.0 * share);
        let alone = matches!(&*look.groups, [group] if group.at == 0 && !look.pair) && look.texts.is_empty();
        let near = first.filter(|_| look.run == 0 && !before && (common || alone));
        end |= parts.iter().any(|part| part.end && !(before && part.before == Some(Set::of(b"\n"))));
        let few = look.run == 0 || first.is_some_and(|first| self::share(first) < 0.45);
        let brief_to = match (look.groups.len(), look.ranges) {
            (1, 0 | 1) => 0,
            _ if !few => 0,
            (1 | 2, _) | (_, 2..) => BRIEF / 2,
            _ => BRIEF,
        };
        let heads = parts.iter().map(|part| left(&look, before.then(|| part.before.unwrap_or(Set::ALL)).into_iter().chain(part.bytes.iter().copied())));
        let sift = look.run == 0 && !parts.is_empty() && heads.fold(0.0, f32::max) < 0.8;
        let brief = (brief_to > 0 || sift).then(|| Box::new(Brief::new(&parts, before)));

        let zero = begin.map_or(0.0, self::share) + if before { first.map_or(1.0, self::share) } else { 0.0 };
        Some((Start { look, before, begin, zero: zero.min(1.0), end, every: u32::MAX, near: near.map(Box::new), common, brief, brief_to, sift }, share))
    }

    /// The parts of `s`, a text in either case, that only ASCII characters fold
    /// to.
    fn plain(&self, s: &[u8]) -> Vec<std::ops::Range<usize>> {
        let enc = self.enc;
        // The kelvin sign, the long s and the ligatures fold to some of these,
        // and letters like U+01F0 to others and a mark, which `s` may lack.
        let only = |i: usize| {
            enc.ascii_only()
                || enc.is_utf8()
                    && match s[i].to_ascii_lowercase() {
                        b'k' | b's' | b'f' => false,
                        b'i' | b'l' | b't' if i > 0 && matches!(s[i - 1].to_ascii_lowercase(), b's' | b'f') => false,
                        b'a' | b'h' | b'i' | b'j' | b't' | b'w' | b'y' => i + 1 < s.len(),
                        _ => true,
                    }
        };
        let mut parts: Vec<std::ops::Range<usize>> = vec![];
        for i in (0..s.len()).filter(|&i| only(i)) {
            match parts.last_mut() {
                Some(part) if part.end == i => part.end += 1,
                _ => parts.push(i..i + 1),
            }
        }
        parts
    }

    /// Takes the lookaheads and the lookbehinds out, as if they all matched.
    /// `looks` gets where the lookaheads were, what they start with and what
    /// they need.
    fn pass_looks(&mut self, looks: &mut Vec<(usize, First, Option<Found>)>) -> Option<()> {
        let mut i = 0;
        while i < self.ops.len() {
            let to = match self.ops[i] {
                Op::Absent { to, .. } => to as usize,
                Op::Behind(n) => self.behind(i + 1, n)?,
                Op::Look | Op::Not(_) | Op::NotBehind { .. } => {
                    let look = self.ops[i] == Op::Look;
                    let mut depth = 1;
                    let mut end = i + 1;
                    while depth > 0 {
                        match self.ops[end] {
                            Op::Look | Op::Not(_) | Op::NotBehind { .. } => depth += 1,
                            Op::Back | Op::NotEnd => depth -= 1,
                            _ => {}
                        }
                        end += 1;
                    }
                    if look {
                        let first = self.first(i + 1);
                        let plain = |op: &Op| !matches!(op, Op::Look | Op::Not(_) | Op::NotBehind { .. } | Op::Behind(_));
                        let need = if self.ops[i + 1..end - 1].iter().all(plain) { self.need_of(i + 1, end - 1, Wanted { looks: &[], starts: 1.0 }, 1) } else { None };
                        looks.push((i, first, need));
                    }
                    end
                }
                _ => {
                    i += 1;
                    continue;
                }
            };
            self.ops[i] = Op::Jump(to as u32);
            self.ops[i + 1..to].fill(Op::Fail);
            i = to;
        }
        Some(())
    }

    /// The last bytes of what the operation at `i` takes.
    fn lasts(&self, i: usize) -> Set {
        match self.ops[i] {
            Op::Byte(c) => Set::of(&[c]),
            Op::Text { len, at } => Set::of(&self.text(at, len)[usize::from(len) - 1..]),
            Op::Fold { len, at, .. } => {
                let c = self.text(at, len)[usize::from(len) - 1];
                cases(c).or(match self.utf8 {
                    true if LASTS.contains(&c.to_ascii_lowercase()) => TRAILS,
                    true => Set::default(),
                    false => Set::WIDE,
                })
            }
            Op::WideFold { .. } if !self.utf8 => Set::ALL,
            Op::WideFold { len, at } => match self.text(at, len)[usize::from(len) - 1] {
                c if c.is_ascii() => cases(c).or(TRAILS),
                _ => TRAILS,
            },
            op if op.is_open() || matches!(op, Op::Single(_)) => Set::ALL,
            Op::One(class) | Op::Run { class, .. } | Op::Times { class, .. } | Op::Lazy { class, .. } => {
                match self.leads(class) {
                    leads if !self.utf8 => leads,
                    leads if leads.and(LEADS) == Set::default() => leads,
                    leads => leads.less(LEADS).or(TRAILS),
                }
            }
            _ => Set::default(),
        }
    }

    /// The bytes that the operation at `i` takes.
    fn takes(&self, i: usize) -> Set {
        match self.ops[i] {
            Op::Text { len, at } => Set::of(self.text(at, len)),
            op @ (Op::Fold { at, .. } | Op::WideFold { at, .. }) => {
                let len = match op {
                    Op::Fold { len, .. } => len.into(),
                    Op::WideFold { len, .. } => usize::from(len),
                    _ => 0,
                };
                self.text(at, len).iter().filter(|c| c.is_ascii()).fold(Set::WIDE, |set, &c| set.or(cases(c)))
            }
            Op::One(class) | Op::Run { class, .. } | Op::Times { class, .. } | Op::Lazy { class, .. } => {
                let class = self.class(class);
                if class.wide == NO_WIDE { class.bytes } else { class.bytes.or(Set::WIDE) }
            }
            _ => self.lasts(i),
        }
    }

    /// How many bytes the operation at `i` takes at least and at most.
    fn width(&self, i: usize) -> (usize, usize) {
        let most = |class: u8| {
            let class = self.class(class);
            if self.utf8 && (class.wide != NO_WIDE || class.bytes.and(Set::WIDE) != Set::default()) { 4 } else { 1 }
        };
        match self.ops[i] {
            Op::Byte(_) => (1, 1),
            Op::Text { len, .. } => (len.into(), len.into()),
            // No character that is not ASCII takes fewer bytes than it folds to.
            Op::Fold { len, .. } => (len.into(), usize::from(len) * if self.utf8 { 3 } else { 1 }),
            Op::WideFold { len, .. } => (1, 4 * usize::from(len)),
            Op::One(class) => (1, most(class)),
            Op::Single(_) => (1, 4),
            Op::Run { min, .. } => (min.into(), FAR),
            Op::Times { min, max: NO_MAX, .. } => (min.into(), FAR),
            Op::Times { class, min, max, .. } => (min.into(), usize::from(max) * most(class)),
            Op::Lazy { .. } => (0, FAR),
            op if op.is_open() => (0, FAR),
            _ => (0, 0),
        }
    }

    /// How many bytes the operations from `from` on take at least and at most
    /// to get from `pc` to `to`.
    fn distance(&self, from: usize, pc: usize, to: usize) -> (usize, usize) {
        let mut least = vec![FAR; to - from + 1];
        let mut most = (from..to).fold(0, |most, i| add(most, self.width(i).1));
        least[pc - from] = 0;
        loop {
            let mut again = false;
            for i in from..to {
                let here = least[i - from];
                let mut op = self.ops[i];
                let jump = matches!(op, Op::Jump(_) | Op::Fail);
                if let Some(&mut next) = op.to() {
                    let next = next as usize;
                    if next <= i {
                        most = FAR;
                    }
                    if here < least[next - from] {
                        least[next - from] = here;
                        again |= next <= i;
                    }
                }
                let next = add(here, self.width(i).0);
                if !jump && next < least[i + 1 - from] {
                    least[i + 1 - from] = next;
                }
            }
            if !again {
                return (least[to - from], most);
            }
        }
    }

    /// The rarest bytes that every match has, and how common they are.
    fn need(&mut self, wanted: Wanted) -> Option<(Need, f32)> {
        let found = self.need_of(0, usize::MAX, wanted, 0)?;
        let (mut look, mut share) = look(&found.guesses, &found.texts);
        share = share.min(found.share);
        if let [head] = &*found.heads {
            share = look_for_run(&mut look, &head[..head.len() - usize::from(found.open)]).unwrap_or(share);
        }
        let left = found.heads.iter().map(|head| left(&look, head.iter().copied())).fold(0.0, f32::max);
        let sift = look.run == 0 && left < 0.8;
        share *= if sift { 0.2 + 0.8 * left } else { 1.0 };
        let brief = sift.then(|| {
            let heads: Vec<Head> = found.heads.into_iter().map(Head::new).collect();
            Box::new(Brief::new(&heads, false))
        });
        let need = Need { look, min: found.min as u32, max: found.max as u32, prefix: found.prefix, brief };
        (found.min < FAR).then_some((need, share))
    }

    /// Where every match gets to after `pc`, as no jump in between leaves the
    /// operations from the first place on before the second.
    fn meet(&self, pc: usize) -> (usize, usize) {
        let (mut from, mut next) = (pc, pc + 1);
        let mut i = from;
        while i < next {
            let mut op = self.ops[i];
            i += 1;
            if let Some(&mut to) = op.to() {
                let to = to as usize;
                next = next.max(to);
                if to < from {
                    (from, i) = (to, to);
                }
            }
        }
        (from, next)
    }

    /// What is in every match in a row, if there are `least` of them. Only the
    /// first `classes` are those of the plan.
    fn links(&self, classes: u8, least: usize) -> Vec<Link> {
        let mut links: Vec<(Link, f32)> = vec![];
        let mut pc = 0;
        // The byte before, if there is one.
        let mut prev: Option<Set> = None;
        while pc < self.ops.len() {
            let byte = |c: u8, before: u8| (Link { before, class: KEEP, byte: c }, share(Set::of(&[c])));
            let before = || {
                // How common those are that it leaves out.
                let others = |i: u8| common(Set::ALL.less(self.class(i).bytes));
                let has = |&i: &u8| prev.is_some_and(|prev| prev.less(self.class(i).bytes) == Set::default()) && others(i) > 0.05;
                (0..classes).filter(has).max_by(|&i, &j| others(i).total_cmp(&others(j))).unwrap_or(KEEP)
            };
            let link = match self.ops[pc] {
                Op::End | Op::Fail => break,
                Op::Jump(next) if next as usize <= pc => break,
                Op::Jump(next) => {
                    pc = next as usize;
                    continue;
                }
                Op::Byte(c) => Some(byte(c, before())),
                Op::Text { len, at } => {
                    let one = |&c: &u8| share(Set::of(&[c]));
                    self.text(at, len).iter().min_by(|a, b| one(a).total_cmp(&one(b))).map(|&c| byte(c, KEEP))
                }
                Op::One(i) | Op::Run { class: i, min: 1.., .. } | Op::Times { class: i, min: 1.., .. } if self.class(i).wide == NO_WIDE => {
                    Some((Link { before: before(), class: i, byte: 0 }, share(self.class(i).bytes)))
                }
                _ => None,
            };
            links.extend(link.filter(|link| link.1 < LINK));
            let (from, next) = self.meet(pc);
            let lasts = self.last_bytes(from, next).0;
            prev = if self.distance(from, pc, next).0 > 0 { Some(lasts) } else { prev.map(|prev| prev.or(lasts)) };
            pc = next;
        }
        while links.len() > LINKS {
            let most = (0..links.len()).max_by(|&i, &j| links[i].1.total_cmp(&links[j].1)).unwrap();
            links.remove(most);
        }
        if links.len() < least { vec![] } else { links.into_iter().map(|link| link.0).collect() }
    }

    /// The string that the operation at `i` starts with, if it has one.
    fn text_of(&self, i: usize) -> Option<Text> {
        match self.ops[i] {
            Op::Text { len, at } => Some(Text { at, len, fold: false }),
            Op::Fold { len, at, .. } => {
                let plain = self.plain(self.text(at, len)).first().map_or(0, |part| if part.start == 0 { part.end } else { 0 });
                (plain > 1).then_some(Text { at, len: plain as u16, fold: true })
            }
            _ => None,
        }
    }

    /// The same for the operations from `pc` on to `to`. It goes past what is
    /// not in every match, `depth` branches down.
    fn need_of(&mut self, mut pc: usize, to: usize, wanted: Wanted, depth: usize) -> Option<Found> {
        let (mut min, mut max, mut prefix) = (0, 0, Set::default());
        // The byte before, once there is one.
        let mut prev = Set::default();
        let mut best: Option<Found> = None;
        for _ in 0..2 * self.ops.len() {
            if pc >= to || self.follow < NEED_STEPS {
                break;
            }
            self.follow -= NEED_STEPS;
            let op = self.ops[pc];
            // The last byte can be past the end of the string if `open` is set.
            let (mut head, mut open) = (vec![], false);
            if op.takes() || matches!(op, Op::Alt { .. }) {
                open = self.follow_bytes(pc, 0, &mut head);
            }
            let mut found = |guess: Guess, text: Option<Text>, head: Vec<Set>, min: usize, max: usize, prefix: Set| {
                let least = best.as_ref().map_or(f32::MAX, |best| wanted.cost(best));
                // What is at the start is looked for anyway.
                if (max > 0 || depth > 0) && guess.share() * if text.is_some() { TEXT / 2.0 } else { 0.5 } < least {
                    let (look, share) = self::look(&[guess], text.as_slice());
                    // More of the same follow each other, and then there are none
                    // for long.
                    let same = guess.gap > 0 && guess.first == guess.second && share < 0.1;
                    let share = share * if same { 1.0 - guess.share() / common(guess.first) } else { 1.0 };
                    let found = Found {
                        guesses: vec![guess],
                        heads: vec![head],
                        open,
                        texts: text.into_iter().collect(),
                        min,
                        max,
                        prefix,
                        share,
                        cost: share + look.cost(),
                    };
                    if wanted.cost(&found) < least {
                        best = Some(found);
                    }
                }
            };
            let look = wanted.looks.iter().find(|look| look.0 == pc);
            if let Some((_, _, Some(new))) = look {
                if let [guess] = *new.guesses {
                    found(guess, new.texts.first().copied(), new.heads[0].clone(), add(min, new.min), add(max, new.max), prefix.or(new.prefix));
                }
            }
            let look = look.map(|look| look.1);
            let takes = self.takes(pc);
            if look.is_some() || op.takes() || matches!(op, Op::EndLine | Op::LastLine) {
                let next = look.unwrap_or_else(|| self.first(pc));
                if min > 0 {
                    let guess = Guess::pair(0, prev, next);
                    // Every string has an end, but this tells where the match
                    // that ends there starts.
                    if !next.end || share(prev) < 0.5 || !prefix.has(b' ') {
                        let after = if look.is_none() && op.takes() { &head } else { &vec![next.bytes] };
                        found(guess, None, [&[prev], &**after].concat(), min - 1, if max == FAR { FAR } else { max - 1 }, prefix);
                    }
                } else if !next.end {
                    let guess = Guess::pair(0, next.bytes, self.any());
                    found(guess, None, head.clone(), 0, max, prefix);
                }
            }
            if let Some(guess) = Guess::rarest(&head[..head.len() - usize::from(open)], false, false) {
                found(guess, self.text_of(pc), head.clone(), min, max, prefix);
            }
            match op {
                Op::Text { len: len @ 2.., at } => {
                    let bytes: Vec<Set> = self.text(at, len).iter().map(|&c| Set::of(&[c])).collect();
                    if let Some(guess) = Guess::rarest(&bytes, false, false) {
                        found(guess, Some(Text { at, len, fold: false }), head, min, max, prefix);
                    }
                }
                Op::Fold { len, at, .. } => {
                    let s = self.text(at, len);
                    if let Some(part) = self.plain(s).into_iter().max_by_key(|part| part.len()).filter(|part| part.len() > 1) {
                        let bytes: Vec<Set> = s[part.clone()].iter().map(|&c| cases(c)).collect();
                        let text = Text { at: at + part.start as u32, len: part.len() as u16, fold: true };
                        let far = add(max, part.start * if self.utf8 { 3 } else { 1 });
                        if let Some(guess) = Guess::rarest(&bytes, false, false) {
                            let prefix = if part.start > 0 { prefix.or(takes) } else { prefix };
                            found(guess, Some(text), bytes, min + part.start, far, prefix);
                        }
                    }
                }
                Op::End | Op::Fail => break,
                Op::Jump(next) if depth > 0 && next as usize <= pc => return None,
                Op::Jump(next) => {
                    pc = next as usize;
                    continue;
                }
                _ => {}
            }
            let (from, next) = self.meet(pc);
            if matches!(op, Op::Alt { .. }) && depth < 4 {
                let least = best.as_ref().map_or(f32::MAX, |best| wanted.cost(best));
                if let Some(mut new) = self.need_of_any(pc, next, wanted, depth + 1, least) {
                    new.min = add(new.min, min);
                    new.max = add(new.max, max);
                    new.prefix = new.prefix.or(prefix);
                    if (new.max > 0 || depth > 0) && wanted.cost(&new) < least {
                        best = Some(new);
                    }
                }
            }
            let (shortest, longest) = self.distance(from, pc, next);
            (min, max) = (add(min, shortest), add(max, longest));
            let lasts = self.last_bytes(from, next).0;
            prev = if shortest > 0 { lasts } else { prev.or(lasts) };
            prefix = (from..next).fold(prefix, |set, i| set.or(self.takes(i)));
            pc = next;
        }
        best
    }

    /// What each of the branches from `pc` on to `next` needs, if all do and it
    /// costs less than `least`.
    fn need_of_any(&mut self, mut pc: usize, next: usize, wanted: Wanted, depth: usize, least: f32) -> Option<Found> {
        let mut all: Option<Found> = None;
        loop {
            let (branch, other) = match self.ops[pc] {
                Op::Switch(_) => {
                    pc += 1;
                    continue;
                }
                Op::Alt { to, .. } if to as usize > pc => (pc + 1, Some(to as usize)),
                Op::Alt { .. } | Op::Skip { .. } | Op::SkipLast { .. } => return None,
                _ => (pc, None),
            };
            let new = self.need_of(branch, next, wanted, depth)?;
            let all = match &mut all {
                None => all.insert(new),
                Some(all) => {
                    all.guesses.extend(new.guesses);
                    all.heads.extend(new.heads);
                    if all.texts.is_empty() || new.texts.is_empty() {
                        all.texts.clear();
                    } else {
                        all.texts.extend(new.texts);
                    }
                    all.min = all.min.min(new.min);
                    all.max = all.max.max(new.max);
                    all.prefix = all.prefix.or(new.prefix);
                    all.share += new.share;
                    all.cost += new.cost;
                    all
                }
            };
            if all.guesses.len() > JOINED || all.cost >= least {
                return None;
            }
            match other {
                Some(other) if other < next => pc = other,
                Some(_) => return None,
                None => break,
            }
        }
        all
    }

    /// The last byte that the operations from `from` on take before they get to
    /// `to`, and whether they can do so without one.
    fn last_bytes(&self, from: usize, to: usize) -> (Set, bool) {
        // From where `to` can be reached without a byte.
        let mut ends = vec![false; to - from + 1];
        ends[to - from] = true;
        loop {
            let mut more = false;
            for i in (from..to).rev() {
                let ends_at = |i: usize| i.checked_sub(from).is_some_and(|i| ends.get(i) == Some(&true));
                let end = match self.ops[i] {
                    Op::Jump(next) => ends_at(next as usize),
                    Op::Alt { to: next, .. } | Op::Same { to: next, .. } => ends_at(i + 1) || ends_at(next as usize),
                    Op::Fail => false,
                    _ => ends_at(i + 1) && self.width(i).0 == 0,
                };
                more |= end && !ends[i - from];
                ends[i - from] |= end;
            }
            if !more {
                break;
            }
        }
        let last = (from..to).filter(|&i| ends[i + 1 - from]).fold(Set::default(), |set, i| set.or(self.lasts(i)));
        (last, ends[0])
    }

    /// How a match ends that ends with the string, and where it can start then.
    fn tail(&mut self) -> Option<Tail> {
        let (ends, parts) = (self.ends(), self.parts());
        (!ends.is_empty() || !parts.is_empty()).then(|| Tail { ends: ends.into(), parts: parts.into() })
    }

    /// Where the operation at `i` can go on.
    fn follows(&self, i: usize) -> impl Iterator<Item = usize> {
        let mut op = self.ops[i];
        let next = !matches!(op, Op::Jump(_) | Op::Fail | Op::End);
        next.then_some(i + 1).into_iter().chain(op.to().map(|&mut to| to as usize))
    }

    /// The last bytes of every match, from the end, as far as they tell
    /// anything.
    fn ends(&self) -> Vec<Set> {
        // Before an operation, and the rest of one: how many bytes of a text are
        // left, or `AGAIN` for one more time.
        const AGAIN: usize = usize::MAX;
        let mut ends = vec![];
        let mut ways: Vec<_> = (0..self.ops.len()).flat_map(|from| self.follows(from).map(move |to| (to, from))).collect();
        ways.sort_unstable();
        let mut states = vec![(self.ops.len() - 1, 0)];
        while ends.len() < ENDS {
            let (mut bytes, mut before, mut i) = (Set::default(), vec![], 0);
            // Whether anything can be before the byte.
            let mut open = false;
            while let Some(&(pc, left)) = states.get(i) {
                i += 1;
                if left == 0 {
                    if pc == 0 {
                        return ends;
                    }
                    let first = ways.partition_point(|way| way.0 < pc);
                    for &(_, from) in ways[first..].iter().take_while(|way| way.0 == pc) {
                        let op = self.ops[from];
                        let left = match op {
                            Op::Text { len, .. } | Op::Fold { len, .. } => len.into(),
                            _ if op.takes() || op.is_open() => AGAIN,
                            _ => 0,
                        };
                        let empty = matches!(op, Op::Run { min: 0, .. } | Op::Times { min: 0, .. } | Op::Lazy { .. });
                        for state in [Some((from, left)), empty.then_some((from, 0))].into_iter().flatten() {
                            if !states.contains(&state) {
                                states.push(state);
                            }
                        }
                        if states.len() > WAYS {
                            return ends;
                        }
                    }
                    continue;
                }
                match self.ops[pc] {
                    Op::Text { at, len } => bytes = bytes.or(Set::of(&self.text(at, len)[left - 1..left])),
                    Op::Fold { at, len, .. } => {
                        let c = self.text(at, len)[left - 1];
                        bytes = bytes.or(cases(c));
                        if !self.enc.ascii_only() && (!self.utf8 || LASTS.contains(&c.to_ascii_lowercase())) {
                            bytes = bytes.or(if self.utf8 { TRAILS } else { Set::WIDE });
                            open = true;
                        }
                    }
                    op => {
                        bytes = bytes.or(self.lasts(pc));
                        open |= !matches!(op, Op::Byte(_)) && !self.narrow(op);
                        if matches!(op, Op::Run { .. } | Op::Times { .. } | Op::Lazy { .. }) {
                            before.push((pc, AGAIN));
                        }
                    }
                }
                before.push((pc, if left == AGAIN { 0 } else { left - 1 }));
            }
            if bytes == Set::ALL {
                break;
            }
            ends.push(bytes);
            if open {
                break;
            }
            before.sort_unstable();
            before.dedup();
            states = before;
        }
        while ends.last().is_some_and(|&set| share(set) > 0.7) {
            ends.pop();
        }
        ends
    }

    /// Whether every match ends where a line does.
    fn ends_line(&self) -> bool {
        // From the start and from all that takes something, no way leads to the
        // end without passing the end of a line.
        let takes = |op: Op| op.takes() || op.is_open();
        let mut seen = vec![false; self.ops.len()];
        let mut left = vec![0];
        left.extend((0..self.ops.len()).filter(|&pc| takes(self.ops[pc])).flat_map(|pc| self.follows(pc)));
        while let Some(pc) = left.pop() {
            if pc + 1 == self.ops.len() {
                return false;
            }
            if takes(self.ops[pc]) || matches!(self.ops[pc], Op::EndLine | Op::LastLine | Op::EndText) || std::mem::replace(&mut seen[pc], true) {
                continue;
            }
            left.extend(self.follows(pc));
        }
        true
    }

    /// Whether all the characters of the class of `op` take a byte.
    fn narrow(&self, op: Op) -> bool {
        match op {
            Op::One(class) | Op::Run { class, .. } | Op::Times { class, .. } | Op::Lazy { class, .. } => {
                let class = self.class(class);
                self.enc.ascii_only() || self.utf8 && class.wide == NO_WIDE && class.bytes.and(Set::WIDE) == Set::default()
            }
            _ => false,
        }
    }

    /// The ways that a match can start, if that tells where.
    fn parts(&mut self) -> Vec<Part> {
        let heads = self.heads();
        if heads.open || heads.list.len() * self.ops.len() > PART_STEPS {
            return vec![];
        }
        let mut parts: Vec<Part> = vec![];
        for &(i, anchor) in &heads.list {
            let anchor = self.ops.get(anchor as usize).filter(|_| !heads.mixed);
            let (begin, line) = (anchor == Some(&Op::Begin), anchor == Some(&Op::BeginLine));
            let mut seen = vec![false; self.ops.len()];
            let mut left = vec![i as usize];
            let mut part = Part { begin, line, used: Set::default(), max: 0 };
            while let Some(i) = left.pop() {
                if std::mem::replace(&mut seen[i], true) {
                    continue;
                }
                part.used = part.used.or(self.takes(i));
                let again = self.follows(i).any(|to| to <= i);
                part.max = add(part.max as usize, if again { FAR } else { self.width(i).1 }) as u32;
                left.extend(self.follows(i));
            }
            // It takes long to look for what is rare.
            let others = shares(Set::ALL.less(part.used).less(Set::WIDE));
            if others * 100 < ASCII {
                part.used = Set::ALL;
            }
            let parts_full = parts.len() >= PARTS;
            let same = |other: &&mut Part| (other.begin, other.line) == (begin, line) && (parts_full || (other.used, other.max) == (part.used, part.max));
            match parts.iter_mut().find(same) {
                Some(other) => (other.used, other.max) = (other.used.or(part.used), other.max.max(part.max)),
                None => parts.push(part),
            }
        }
        if parts.iter().any(|part| !part.begin && !part.line && part.used == Set::ALL && part.max as usize == FAR) { vec![] } else { parts }
    }
}

/// The two places in which `parts` have the rarest bytes, if they are only a few
/// there, or the three.
fn columns(parts: &[Head], three: bool) -> Option<Vec<Guess>> {
    let n = parts.iter().map(|part| part.bytes.len() - usize::from(part.open)).min()?.min(8);
    let few = |i: usize| parts.iter().all(|part| part.bytes[i].bytes().take(3).count() < 3);
    let places: Vec<usize> = (0..n).filter(|&i| few(i)).collect();
    let mut best: Option<(f32, Vec<Guess>)> = None;
    for &i in &places {
        for &j in places.iter().filter(|&&j| j > i) {
            for k in places.iter().filter(|&&k| k > j).map(|&k| Some(k)).chain([None]).filter(|k| k.is_some() == three) {
                let mut guesses: Vec<Guess> = vec![];
                for part in parts {
                    let (first, second) = (part.bytes[i], part.bytes[j]);
                    let third = k.map(|k| (k + 1, part.bytes[k]));
                    if !guesses.iter().any(|g| g.first == first && g.second == second && g.third == third) {
                        guesses.push(Guess { at: i + 1, gap: j - i, first, second, open: false, third });
                    }
                    if guesses.len() > GROUPS {
                        break;
                    }
                }
                if guesses.len() > GROUPS {
                    continue;
                }
                let cost = guesses.iter().map(|g| g.share() + 0.0008).sum();
                if best.as_ref().is_none_or(|best| cost < best.0) {
                    best = Some((cost, guesses));
                }
            }
        }
    }
    best.map(|best| best.1)
}

/// Groups that take in what `guesses` do, no more than `most` unless that is
/// zero. None if there are too many.
fn join(guesses: impl Iterator<Item = Option<Guess>>, most: usize) -> Option<Vec<Guess>> {
    let mut joins = Joins::default();
    // To find the closest ones of many takes long.
    let mut limit = MANY;
    for g in guesses {
        joins.add(g?);
        if most == 0 && joins.list.len() > GROUPS {
            return None;
        }
        if most > 0 && joins.list.len() > limit {
            limit = 4 * most;
            while joins.list.len() > limit {
                joins.join_closest();
            }
        }
    }
    while most > 0 && joins.list.len() > most {
        joins.join_closest();
    }
    Some(joins.list.into_iter().map(|join| join.guess).collect())
}

/// Groups of guesses, of which the closest ones are joined.
#[derive(Default)]
struct Joins {
    list: Vec<Join>,
    /// The ones that changed since `closest` was looked for.
    changed: Vec<usize>,
}

struct Join {
    guess: Guess,
    share: f32,
    /// The one after it that makes the least more common with it, and how much.
    closest: (usize, f32),
}

impl Joins {
    fn add(&mut self, g: Guess) {
        let like = |h: &Guess| (h.at, h.gap, h.open) == (g.at, g.gap, g.open);
        let none = Set::default();
        if self.list.iter().any(|h| like(&h.guess) && g.first.less(h.guess.first) == none && g.second.less(h.guess.second) == none) {
            return;
        }
        let same = |h: &Join| like(&h.guess) && (h.guess.first == g.first || h.guess.second == g.second);
        let i = self.list.iter().position(same).unwrap_or(self.list.len());
        match self.list.get_mut(i) {
            Some(h) => h.guess = h.guess.join(&g),
            None => self.list.push(Join { guess: g, share: 0.0, closest: (i, f32::MAX) }),
        }
        if !self.changed.contains(&i) {
            self.changed.push(i);
        }
    }

    /// Joins the two that make the least more common.
    fn join_closest(&mut self) {
        for &i in &self.changed {
            self.list[i].share = self.list[i].guess.share();
        }
        for i in std::mem::take(&mut self.changed) {
            self.change(i);
        }
        let Some(i) = (0..self.list.len()).min_by(|&i, &j| self.list[i].closest.1.total_cmp(&self.list[j].closest.1)) else { return };
        let j = self.list[i].closest.0;
        let other = self.list.remove(j);
        self.list[i].guess = self.list[i].guess.join(&other.guess);
        self.list[i].share = self.list[i].guess.share();
        for k in 0..self.list.len() {
            match self.list[k].closest.0.cmp(&j) {
                Ordering::Equal => self.list[k].closest = self.find(k),
                Ordering::Greater => self.list[k].closest.0 -= 1,
                Ordering::Less => {}
            }
        }
        self.change(i);
    }

    fn change(&mut self, i: usize) {
        for k in 0..i {
            if self.list[k].closest.0 == i {
                self.list[k].closest = self.find(k);
            } else {
                let more = self.more(k, i);
                if more < self.list[k].closest.1 {
                    self.list[k].closest = (i, more);
                }
            }
        }
        self.list[i].closest = self.find(i);
    }

    fn find(&self, i: usize) -> (usize, f32) {
        (i + 1..self.list.len()).map(|j| (j, self.more(i, j))).min_by(|a, b| a.1.total_cmp(&b.1)).unwrap_or((i, f32::MAX))
    }

    fn more(&self, i: usize, j: usize) -> f32 {
        let (a, b) = (&self.list[i], &self.list[j]);
        a.guess.join(&b.guess).share() - a.share - b.share
    }
}

#[test]
fn folds_to_ascii() {
    for code in 0x80..=0x10ffff {
        let Some(c) = char::from_u32(code) else { continue };
        let mut buf = [0; 4];
        let bytes = c.encode_utf8(&mut buf).as_bytes();
        let mut p = 0;
        let fold = crate::unicode::fold(bytes, &mut p);
        if fold[0].is_ascii() {
            let (first, second) = fold_heads(fold[0]);
            assert!(first.has(bytes[0]) && second.has(bytes[1]), "{c:?}");
            assert!(!fold.is_ascii() || LASTS.contains(fold.last().unwrap()), "{c:?}");
            assert!(!fold.is_ascii() || (fold.len()..=3 * fold.len()).contains(&bytes.len()), "{c:?}");
        }
    }
}
