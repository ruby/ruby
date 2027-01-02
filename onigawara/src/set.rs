//! Sets of bytes.

use crate::ast::BitSet;
use crate::data::*;

/// A set of bytes.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(crate) struct Set(pub(crate) [u64; 4]);

impl From<BitSet> for Set {
    fn from(BitSet(words): BitSet) -> Set {
        Set(std::array::from_fn(|i| u64::from(words[2 * i]) | (u64::from(words[2 * i + 1]) << 32)))
    }
}

impl Set {
    pub(crate) const ALL: Set = Set([!0; 4]);
    /// The bytes that are not ASCII.
    pub(crate) const WIDE: Set = Set([0, 0, !0, !0]);
    /// What `word` accepts.
    pub(crate) const WORD: Set = Set([0x03ff_0000_0000_0000, 0x07ff_fffe_87ff_fffe, 0, 0]);

    pub(crate) fn of(bytes: &[u8]) -> Set {
        let mut set = Set::default();
        for &c in bytes {
            set.0[usize::from(c >> 6)] |= 1 << (c & 63);
        }
        set
    }

    pub(crate) fn from_fn(f: impl Fn(u8) -> bool) -> Set {
        let mut set = Set::default();
        for c in 0..=255 {
            set.0[usize::from(c >> 6)] |= u64::from(f(c)) << (c & 63);
        }
        set
    }

    /// The bytes `low..=high`.
    pub(crate) fn range(low: u8, high: u8) -> Set {
        Set(std::array::from_fn(|i| {
            let (from, to) = (low.max(64 * i as u8), high.min(64 * i as u8 + 63));
            if from > to { 0 } else { (!0 << (from & 63)) & (!0 >> (63 - (to & 63))) }
        }))
    }

    #[inline]
    pub(crate) fn has(&self, c: u8) -> bool {
        (self.0[usize::from(c >> 6)] >> (c & 63)) & 1 != 0
    }

    pub(crate) fn or(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] | other.0[i]))
    }

    pub(crate) fn and(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] & other.0[i]))
    }

    pub(crate) fn less(self, other: Set) -> Set {
        Set(std::array::from_fn(|i| self.0[i] & !other.0[i]))
    }

    /// The only byte, if there is one.
    pub(crate) fn single(self) -> Option<u8> {
        let mut bytes = self.bytes();
        bytes.next().filter(|_| bytes.next().is_none())
    }

    /// The bytes in order.
    pub(crate) fn bytes(self) -> impl Iterator<Item = u8> {
        self.0.into_iter().zip([0, 64, 128, 192]).flat_map(|(mut bits, base)| {
            std::iter::from_fn(move || {
                let c = (bits != 0).then(|| base + bits.trailing_zeros() as u8);
                bits &= bits.wrapping_sub(1);
                c
            })
        })
    }

    /// The first and the last bytes of its ranges in order.
    pub(crate) fn ranges(self) -> impl Iterator<Item = (u8, u8)> {
        // The first byte from `at` on that is there, or that is not.
        let next = move |at: u32, not: u64| {
            let mut i = at as usize / 64;
            let mut bits = (self.0.get(i)? ^ not) & (!0 << (at % 64));
            while bits == 0 {
                i += 1;
                bits = self.0.get(i)? ^ not;
            }
            Some(i as u32 * 64 + bits.trailing_zeros())
        };
        let mut at = 0;
        std::iter::from_fn(move || {
            let low = next(at, 0)?;
            at = next(low, !0).unwrap_or(256);
            Some((low as u8, (at - 1) as u8))
        })
    }

    /// The bytes that are whole characters of those at `x` of the data.
    pub(crate) fn of_char(prog: Reader, x: usize) -> Set {
        let bits = |at: usize| {
            let bytes: &[u8; SIZE_SET] = prog.p[at..].first_chunk().unwrap();
            let word = |i: usize| u64::from(u32::from_ne_bytes(std::array::from_fn(|j| bytes[4 * i + j])));
            Set(std::array::from_fn(|i| word(2 * i) | (word(2 * i + 1) << 32)))
        };
        match prog.u8(x) {
            CHAR_SET | CHAR_MIX => bits(x + 1),
            CHAR_SET_NOT | CHAR_MIX_NOT => Set(bits(x + 1).0.map(|bits| !bits)),
            CHAR_ANY => Set::ALL.less(Set::of(b"\n")),
            CHAR_ASCII_WORD | CHAR_WORD => Set::WORD,
            CHAR_NOT_ASCII_WORD | CHAR_NOT_WORD => Set::ALL.less(Set::WORD),
            CHAR_ANY_ML | CHAR_WIDE_NOT => Set::ALL,
            _ => Set::default(),
        }
    }
}

#[test]
fn word_set() {
    assert!((0..=255).all(|c: u8| Set::WORD.has(c) == (c.is_ascii_alphanumeric() || c == b'_')));
}
