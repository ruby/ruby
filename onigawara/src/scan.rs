//! Searches for bytes: a word at a time near the start, and then a block at a
//! time in loops that LLVM turns into vector instructions.

use crate::set::Set;

const WORD: usize = 8;
/// How far to look at words.
const NEAR: usize = 16;
const BLOCK: usize = 32;
const LARGE: usize = 64;
/// How many bytes to look at together for more than two ranges.
const MANY: usize = 16;

/// The top bit of each byte.
const TOPS: u64 = all(0x80);

const fn all(byte: u8) -> u64 {
    byte as u64 * 0x0101_0101_0101_0101
}

/// Up to four ranges of bytes. None has bytes both below 0x80 and from there on.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(crate) struct Ranges {
    pub len: u8,
    /// A bit for each one that is for letters of either case, and from `HIGH` on
    /// for each one that is from 0x80 on.
    sides: u8,
    /// What to add to the lower bits of a byte to get the top one if it is not
    /// below the range, and if it is above it.
    from: [u8; 4],
    above: [u8; 4],
}

impl Ranges {
    pub(crate) const NONE: Ranges = Ranges { len: 0, sides: 0, from: [0; 4], above: [0; 4] };
}

/// How far those bits are from the others.
const HIGH: usize = 4;

impl Ranges {
    pub(crate) const fn single(c: u8) -> Ranges {
        Ranges { len: 1, sides: if c < 0x80 { 0 } else { 0xf0 }, from: [0x80 - (c & 0x7f); 4], above: [0x7f - (c & 0x7f); 4] }
    }
}

/// `N` ranges of bytes, or all the others, for looking at a word.
#[derive(Clone, Copy)]
pub(crate) struct Near<const N: usize> {
    from: [u64; N],
    above: [u64; N],
    /// What makes the letters small.
    fold: [u64; N],
    /// The top bits of the range, turned around.
    side: [u64; N],
    others: u64,
}

impl<const N: usize> Near<N> {
    /// The top bits of the bytes that it is for.
    #[inline(always)]
    pub(crate) fn hits(&self, word: &[u8; WORD]) -> u64 {
        let word = u64::from_le_bytes(*word);
        let mut hits = 0;
        for i in 0..N {
            let low = word & !TOPS | self.fold[i];
            hits |= (low + self.from[i]) & !(low + self.above[i]) & (word ^ self.side[i]);
        }
        (hits ^ self.others) & TOPS
    }

    /// The first one from `at` on, where less than a word is left, or the end of
    /// `text`.
    #[inline(always)]
    fn find_last(&self, text: &[u8], at: usize) -> usize {
        let left = text.len().saturating_sub(at);
        let hits = match text.last_chunk() {
            _ if left == 0 => 0,
            Some(word) => self.hits(word) >> (8 * (WORD - left)),
            None => self.hits(&copy(text)) & !(!0 << (8 * text.len())) & (!0 << (8 * at)),
        };
        match text.last_chunk::<WORD>() {
            _ if hits == 0 => text.len(),
            Some(_) => at + hits.trailing_zeros() as usize / 8,
            None => hits.trailing_zeros() as usize / 8,
        }
    }

    #[inline(always)]
    fn any(&self, block: &[u8; BLOCK]) -> bool {
        block.chunks_exact(WORD).fold(0, |any, word| any | self.hits(word.try_into().unwrap())) != 0
    }
}

/// The same for looking at a block.
struct Far<const N: usize> {
    low: [u8; N],
    width: [u8; N],
    fold: [u8; N],
    others: bool,
}

impl<const N: usize> Far<N> {
    #[inline(always)]
    fn has(&self, c: u8) -> bool {
        let mut hit = false;
        for i in 0..N {
            hit |= (c | self.fold[i]).wrapping_sub(self.low[i]) <= self.width[i];
        }
        hit ^ self.others
    }

    #[inline(always)]
    fn any(&self, block: &[u8; LARGE]) -> bool {
        block.iter().fold(false, |any, &c| any | self.has(c))
    }
}

impl Ranges {
    /// The ranges of `set`, or none if it is empty or has more.
    pub(crate) fn of(set: Set) -> Ranges {
        let [a, b, c, d] = set.0.map(u128::from);
        // Where the ranges start and end.
        let bounds = |bits: u128| (bits & !(bits << 1), bits & !(bits >> 1));
        let sides = [(0, bounds(a | (b << 64))), (0x80, bounds(c | (d << 64)))];
        let mut out = Ranges::default();
        if sides.iter().map(|(_, (lows, _))| lows.count_ones() as usize).sum::<usize>() > out.from.len() {
            return out;
        }
        for (side, (mut lows, mut highs)) in sides {
            while lows != 0 {
                out.push(side + lows.trailing_zeros() as u8, side + highs.trailing_zeros() as u8);
                (lows, highs) = (lows & (lows - 1), highs & (highs - 1));
            }
        }
        out.fill();
        out
    }

    /// The ranges of `set`, for which these are, but the letters of both cases can be in
    /// one.
    fn folded(self, set: Set) -> Ranges {
        let plain = self;
        // The letters from 0x40 on, for those from 0x60 on that are there too.
        let both = set.0[1] & 0xffff_ffff & (set.0[1] >> 32);
        if both == 0 {
            return plain;
        }
        let rest = Set([set.0[0], set.0[1] & !(both | (both << 32)), set.0[2], set.0[3]]);
        let (mut out, others) = (Ranges::of(Set([0, both << 32, 0, 0])), Ranges::of(rest));
        let len = out.len + others.len;
        // More than two take the same time.
        let few = if len > 2 { 4 } else { len };
        if out.is_empty() || others.is_empty() && rest != Set::default() || len > 4 || (1..=few).contains(&plain.len) {
            return plain;
        }
        out.sides |= (1 << out.len) - 1;
        for i in 0..usize::from(others.len) {
            let to = usize::from(out.len);
            (out.from[to], out.above[to]) = (others.from[i], others.above[i]);
            out.sides |= ((others.sides >> (HIGH + i)) & 1) << (HIGH + to);
            out.len += 1;
        }
        out.fill();
        out
    }

    /// The ranges of `set`, or with `false` those of all the others if they are
    /// not more.
    pub(crate) fn either(set: Set) -> (Ranges, bool) {
        let all_others = Set::ALL.less(set);
        let (own, others) = (Ranges::of(set), Ranges::of(all_others));
        if own.len == 1 && others.len != 1 {
            return (own, true);
        }
        let (own, others) = (own.folded(set), others.folded(all_others));
        // There are no others for the set of all bytes.
        if others.is_empty() || (1..others.len).contains(&own.len) { (own, true) } else { (others, false) }
    }

    /// Adds the range from `low` to `high`. There has to be room.
    fn push(&mut self, low: u8, high: u8) {
        let i = usize::from(self.len);
        (self.from[i], self.above[i]) = (0x80 - (low & 0x7f), 0x7f - (high & 0x7f));
        self.sides |= (low >> 7) << (HIGH + i);
        self.len += 1;
    }

    /// Makes the unused ranges like the first.
    fn fill(&mut self) {
        for i in self.len.into()..self.from.len() {
            (self.from[i], self.above[i]) = (self.from[0], self.above[0]);
            let side = 1 | (1 << HIGH);
            self.sides = self.sides & !(side << i) | ((self.sides & side) << i);
        }
    }

    #[inline]
    pub(crate) fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// For the bytes in the ranges, or for all the others.
    #[inline(always)]
    pub(crate) fn near<const N: usize>(&self, inside: bool) -> Near<N> {
        let bit = |bits: u8, i: usize| (u64::from(bits >> i) & 1).wrapping_neg();
        Near {
            from: std::array::from_fn(|i| all(self.from[i])),
            above: std::array::from_fn(|i| all(self.above[i])),
            fold: std::array::from_fn(|i| bit(self.sides, i) & all(0x20)),
            side: std::array::from_fn(|i| !bit(self.sides, HIGH + i) & TOPS),
            others: u64::from(inside).wrapping_sub(1),
        }
    }

    #[inline(always)]
    fn far<const N: usize>(&self, inside: bool) -> Far<N> {
        Far {
            low: std::array::from_fn(|i| 0u8.wrapping_sub(self.from[i]) ^ (((!self.sides >> (HIGH + i)) & 1) << 7)),
            width: std::array::from_fn(|i| self.from[i] - 1 - self.above[i]),
            fold: std::array::from_fn(|i| ((self.sides >> i) & 1) << 5),
            others: !inside,
        }
    }

    /// The first byte from `at` on in the ranges, or not in them if `inside` is
    /// not set, or the end of `text`.
    #[inline]
    pub(crate) fn find(&self, inside: bool, text: &[u8], at: usize) -> usize {
        match self.len {
            0 | 1 => self.find_by::<1>(inside, text, at),
            2 => self.find_by::<2>(inside, text, at),
            _ if self.sides & 15 == 0 => self.find_many::<false>(inside, text, at),
            _ => self.find_many::<true>(inside, text, at),
        }
    }

    /// Not zero for each byte of `block` that it is for.
    #[inline(always)]
    fn many<const FOLD: bool>(far: &Far<4>, block: &[u8; MANY]) -> u128 {
        let mut hits = [0; MANY];
        for (hit, &c) in hits.iter_mut().zip(block) {
            for i in 0..4 {
                let c = if FOLD { c | far.fold[i] } else { c };
                *hit |= u8::from(c.wrapping_sub(far.low[i]) <= far.width[i]);
            }
            *hit ^= u8::from(far.others);
        }
        u128::from_le_bytes(hits)
    }

    #[inline(never)]
    fn find_many<const FOLD: bool>(&self, inside: bool, text: &[u8], mut at: usize) -> usize {
        let far = self.far::<4>(inside);
        while let Some(block) = text[at..].first_chunk() {
            let hits = Ranges::many::<FOLD>(&far, block);
            if hits != 0 {
                return at + hits.trailing_zeros() as usize / 8;
            }
            at += MANY;
        }
        let left = text.len() - at;
        let hits = match (text.last_chunk(), text.first_chunk(), text.last_chunk()) {
            _ if left == 0 => 0,
            (Some(block), ..) => Ranges::many::<FOLD>(&far, block) >> (8 * (MANY - left)),
            (_, Some(&first), Some(&last)) => {
                // The two words have some bytes in common, and what is above them is not in the text.
                let shift = 8 * (text.len() - WORD);
                let block = u128::from(u64::from_le_bytes(first)) | (u128::from(u64::from_le_bytes(last)) << shift);
                let hits = Ranges::many::<FOLD>(&far, &block.to_le_bytes()) >> (8 * at);
                hits & ((1 << (8 * left)) - 1)
            }
            _ => return text[at..].iter().position(|&c| far.has(c)).map_or(text.len(), |i| at + i),
        };
        if hits != 0 { at + hits.trailing_zeros() as usize / 8 } else { text.len() }
    }

    // With all the calls at the end, there are no registers to save.
    #[inline(never)]
    fn find_by<const N: usize>(&self, inside: bool, text: &[u8], mut at: usize) -> usize {
        let near = self.near::<N>(inside);
        let end = at + NEAR;
        while let Some(word) = text.get(at..).and_then(|text| text.first_chunk()) {
            let hits = near.hits(word);
            if hits != 0 {
                return at + hits.trailing_zeros() as usize / 8;
            }
            at += WORD;
            if at >= end {
                return self.find_far::<N>(inside, text, at);
            }
        }
        near.find_last(text, at)
    }

    #[inline(never)]
    fn find_far<const N: usize>(&self, inside: bool, text: &[u8], at: usize) -> usize {
        let mut at = self.skip::<N>(inside, text, at);
        let near = self.near::<N>(inside);
        while let Some(word) = text[at..].first_chunk() {
            let hits = near.hits(word);
            if hits != 0 {
                return at + hits.trailing_zeros() as usize / 8;
            }
            at += WORD;
        }
        near.find_last(text, at)
    }

    /// Goes on from `at` to the block that has the first one, or to the end if
    /// it is easy to see that there is none.
    #[inline(never)]
    fn skip<const N: usize>(&self, inside: bool, text: &[u8], mut at: usize) -> usize {
        if text.len() - at >= LARGE {
            let far = self.far::<N>(inside);
            while text[at..].first_chunk().is_some_and(|block| !far.any(block)) {
                at += LARGE;
            }
        }
        let near = self.near::<N>(inside);
        while let Some(block) = text[at..].first_chunk() {
            if near.any(block) {
                return at;
            }
            at += BLOCK;
        }
        if text.last_chunk().is_some_and(|block| !near.any(block)) { text.len() } else { at }
    }

    /// The last one from `from` on.
    #[inline]
    pub(crate) fn rfind(&self, inside: bool, text: &[u8], from: usize) -> Option<usize> {
        match self.len {
            0 | 1 => self.rfind_by::<1>(inside, text, from),
            2 => self.rfind_by::<2>(inside, text, from),
            _ if self.sides & 15 == 0 => self.rfind_many::<false>(inside, text, from),
            _ => self.rfind_many::<true>(inside, text, from),
        }
    }

    #[inline(never)]
    fn rfind_many<const FOLD: bool>(&self, inside: bool, text: &[u8], from: usize) -> Option<usize> {
        let far = self.far::<4>(inside);
        let mut to = text.len();
        while let Some(block) = text[from..to].last_chunk() {
            let hits = Ranges::many::<FOLD>(&far, block);
            if hits != 0 {
                return Some(to - 1 - hits.leading_zeros() as usize / 8);
            }
            to -= MANY;
        }
        let left = to - from;
        let hits = match text[..to].last_chunk() {
            _ if left == 0 => 0,
            Some(block) => Ranges::many::<FOLD>(&far, block) >> (8 * (MANY - left)),
            None => return text[from..to].iter().rposition(|&c| far.has(c)).map(|i| from + i),
        };
        (hits != 0).then(|| from + (127 - hits.leading_zeros() as usize) / 8)
    }

    #[inline(never)]
    fn rfind_by<const N: usize>(&self, inside: bool, text: &[u8], from: usize) -> Option<usize> {
        let near = self.near::<N>(inside);
        let mut to = text.len();
        let mut end = to.saturating_sub(NEAR);
        loop {
            while to > end {
                let left = to - from;
                let hits = match text[..to].last_chunk() {
                    Some(word) => near.hits(word),
                    None => near.hits(&copy(&text[..to])) << (8 * (WORD - to)),
                };
                // Those of the bytes before `from` are the lowest.
                if left < WORD {
                    let hits = if left == 0 { 0 } else { hits >> (8 * (WORD - left)) };
                    return (hits != 0).then(|| from + (63 - hits.leading_zeros() as usize) / 8);
                }
                if hits != 0 {
                    return Some(to - 1 - hits.leading_zeros() as usize / 8);
                }
                to -= WORD;
            }
            if to == from {
                return None;
            }
            to = self.rskip::<N>(inside, text, from, to);
            end = 0;
        }
    }

    /// The same back from `to`.
    #[inline(never)]
    fn rskip<const N: usize>(&self, inside: bool, text: &[u8], from: usize, mut to: usize) -> usize {
        if to - from >= LARGE {
            let far = self.far::<N>(inside);
            while text[from..to].last_chunk().is_some_and(|block| !far.any(block)) {
                to -= LARGE;
            }
        }
        let near = self.near::<N>(inside);
        while let Some(block) = text[from..to].last_chunk() {
            if near.any(block) {
                return to;
            }
            to -= BLOCK;
        }
        if text[from..].first_chunk().is_some_and(|block| !near.any(block)) { from } else { to }
    }
    /// Passes on where each run of the bytes that are in the ranges, or are
    /// not, starts and ends, from `from` on until `emit` returns false.
    #[inline]
    pub(crate) fn runs(&self, inside: bool, text: &[u8], from: usize, emit: impl FnMut(usize, usize) -> bool) {
        match self.len {
            0 | 1 => self.runs_by::<1>(inside, text, from, emit),
            2 => self.runs_by::<2>(inside, text, from, emit),
            _ => self.runs_by::<4>(inside, text, from, emit),
        }
    }

    #[inline(never)]
    fn runs_by<const N: usize>(&self, inside: bool, text: &[u8], from: usize, mut emit: impl FnMut(usize, usize) -> bool) {
        const WIDTH: usize = 64;
        let far = self.far::<N>(inside);
        let mut open = None;
        for base in (from..text.len()).step_by(WIDTH) {
            let rest = &text[base..];
            let mut end = [0; WIDTH];
            let (block, all) = match rest.first_chunk() {
                Some(block) => (block, !0),
                None => {
                    end[..rest.len()].copy_from_slice(rest);
                    (&end, !(!0 << rest.len()))
                }
            };
            let mut mask: u64 = crate::filter::bits(block.map(|c| u8::from(far.has(c)).wrapping_neg())) & all;
            loop {
                let beg = match open.take() {
                    Some(beg) => beg,
                    None if mask == 0 => break,
                    None => base + mask.trailing_zeros() as usize,
                };
                let first = beg.saturating_sub(base);
                let len = (!(mask >> first)).trailing_zeros() as usize;
                if first + len >= WIDTH {
                    open = Some(beg);
                    break;
                }
                if !emit(beg, base + first + len) {
                    return;
                }
                mask &= !0 << (first + len);
            }
        }
        if let Some(beg) = open {
            emit(beg, text.len());
        }
    }
}

/// The last byte of `text` that is not in `set`.
#[inline]
pub(crate) fn last_other(set: Set, text: &[u8]) -> Option<usize> {
    let near = text.len().saturating_sub(LARGE);
    match text[near..].iter().rposition(|&c| !set.has(c)) {
        Some(i) => Some(near + i),
        None if near == 0 => None,
        None => last_other_far(set, &text[..near]),
    }
}

#[cold]
fn last_other_far(set: Set, text: &[u8]) -> Option<usize> {
    let (ranges, inside) = Ranges::either(set);
    if ranges.is_empty() { text.iter().rposition(|&c| !set.has(c)) } else { ranges.rfind(!inside, text, 0) }
}

/// `text`, which is shorter than a word, and zeros.
#[inline(always)]
fn copy(text: &[u8]) -> [u8; WORD] {
    let mut word = [0; WORD];
    word.iter_mut().zip(text).for_each(|(to, &c)| *to = c);
    word
}

/// The first `byte` in `text`.
#[inline]
pub(crate) fn find_byte(text: &[u8], byte: u8) -> Option<usize> {
    let mut ranges = Ranges::default();
    ranges.push(byte, byte);
    Some(ranges.find(true, text, 0)).filter(|&at| at < text.len())
}

#[test]
fn finds_like_position() {
    let mut set = Set::default();
    for (n, range) in [b'0'..=b'9', 0xc3..=0xff, b'a'..=b'z', b'_'..=b'_', 0..=0].into_iter().enumerate() {
        set = set.or(Set::from_fn(|c| range.contains(&c)));
        let ranges = Ranges::of(set);
        // The fifth is too many.
        assert_eq!(ranges.is_empty(), n == 4);
        for len in (0..200).filter(|_| n < 4) {
            for (at, step) in (0..=len).flat_map(|at| [(at, 5), (at, 150)]) {
                let mut text = vec![b'-'; len];
                let hit = [b'7', 0xd0][usize::from(n > 0 && at % 3 == 0)];
                text.iter_mut().skip(at).step_by(step).for_each(|c| *c = hit);
                for from in [0, 1, 7, 8, 70].into_iter().filter(|&from| from <= len) {
                    for inside in [true, false] {
                        let is = |c: &u8| set.has(*c) == inside;
                        assert_eq!(ranges.find(inside, &text, from), text[from..].iter().position(is).map_or(len, |i| from + i));
                        assert_eq!(ranges.rfind(inside, &text, from), text[from..].iter().rposition(is).map(|i| from + i));
                    }
                }
                assert_eq!(find_byte(&text, hit), text.iter().position(|&c| c == hit));
            }
        }
    }
    assert!((0..=255).all(|c| Ranges::of(Set::ALL).find(true, &[c], 0) == 0));
}

#[test]
fn letters_of_both_cases_are_one_range() {
    let is_word = |c: u8| c.is_ascii_alphanumeric() || c == b'_';
    let sets: [(&dyn Fn(u8) -> bool, u8); 8] = [
        (&|c| c.is_ascii_lowercase(), 1),
        (&|c| c.is_ascii_alphabetic(), 1),
        (&|c| c.is_ascii_alphanumeric(), 2),
        (&|c| c.is_ascii_hexdigit(), 2),
        (&is_word, 4),
        (&|c| is_word(c) || c == b'-', 4),
        (&|c| is_word(c) || c == b'-' || c == b'+', 0),
        (&|c| c.is_ascii_uppercase() || c == b'x', 2),
    ];
    for (has, len) in sets {
        let set = Set::from_fn(has);
        let ranges = Ranges::of(set).folded(set);
        assert_eq!(ranges.len, len);
        for c in (0..=255).filter(|_| len > 0) {
            assert_eq!(ranges.find(true, &[c], 0) == 0, has(c));
            assert_eq!(ranges.find(true, &[c; 9], 1) == 1, has(c));
            assert_eq!(ranges.far::<4>(true).has(c), has(c));
            assert_eq!(ranges.near::<4>(false).hits(&[c; 8]) != 0, !has(c));
        }
    }
}

#[test]
fn takes_all_bytes_in_ranges() {
    for (low, high) in (0..=255u8).flat_map(|low| (low..=255).step_by(7).map(move |high| (low, high))) {
        let set = Set::from_fn(|c| (low..=high).contains(&c));
        let ranges = Ranges::of(set);
        for c in 0..=255 {
            assert_eq!(ranges.find(true, &[low, c], 1) == 1, set.has(c));
            assert_eq!(ranges.find(true, &[low, 0, 0xff, c, 0x7f, 0x80, 1, 2, 3], 3) == 3, set.has(c));
        }
    }
}
#[test]
fn runs_are_those_of_a_loop() {
    let set = Set::of(b"abcx");
    let mut seed = 1u32;
    for len in (0..300).chain([1000]) {
        let text: Vec<u8> = (0..len).map(|_| {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12345);
            if len % 3 == 0 { b"ab -"[(seed >> 16) as usize % 4] } else if (seed >> 16) & 63 == 0 { b' ' } else { b'x' }
        }).collect();
        for from in [0, 1, 63, 64, 65] {
            for inside in [true, false] {
                let mut found = vec![];
                Ranges::of(set).runs(inside, &text, from, |beg, end| {
                    found.push((beg, end));
                    true
                });
                let mut expected = vec![];
                let mut at = from;
                while at < text.len() {
                    let n = text[at..].iter().take_while(|&&c| set.has(c) == inside).count();
                    if n > 0 {
                        expected.push((at, at + n));
                    }
                    at += n + 1;
                }
                assert_eq!(found, expected, "{len} {from} {inside}");
            }
        }
    }
}
