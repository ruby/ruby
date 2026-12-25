//! Optimized bitset implementation.

use std::mem::ManuallyDrop;

type Entry = u64;
const ENTRY_NUM_BITS: usize = Entry::BITS as usize;
const INLINE_NUM_ENTRIES: usize = 2;

/// The largest capacity that doesn't need a heap allocation.
const INLINE_NUM_BITS: usize = INLINE_NUM_ENTRIES * ENTRY_NUM_BITS;

union Entries {
    inline: [Entry; INLINE_NUM_ENTRIES],
    heap: ManuallyDrop<Box<[Entry]>>,
}

/// A fixed-capacity bit vector. Sets of up to [`INLINE_NUM_BITS`] bits don't allocate.
pub struct BitSet<T: Into<usize> + Copy> {
    entries: Entries,
    /// Capacity, and also the tag for `entries`. Must never change after construction.
    num_bits: usize,
    phantom: std::marker::PhantomData<T>,
}

impl<T: Into<usize> + Copy> Clone for BitSet<T> {
    fn clone(&self) -> Self {
        let entries = if self.is_inline() {
            // SAFETY: `inline` is active when is_inline()
            Entries { inline: unsafe { self.entries.inline } }
        } else {
            // SAFETY: `heap` is active when !is_inline()
            Entries { heap: unsafe { self.entries.heap.clone() } }
        };
        Self { entries, num_bits: self.num_bits, phantom: self.phantom }
    }
}

impl<T: Into<usize> + Copy> Drop for BitSet<T> {
    fn drop(&mut self) {
        if !self.is_inline() {
            // SAFETY: `heap` is active when !is_inline(), and nothing uses it after drop
            unsafe { ManuallyDrop::drop(&mut self.entries.heap) }
        }
    }
}

impl<T: Into<usize> + Copy> std::fmt::Debug for BitSet<T> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("BitSet")
            .field("entries", &self.entries())
            .field("num_bits", &self.num_bits)
            .finish()
    }
}

impl<T: Into<usize> + Copy> BitSet<T> {
    pub fn with_capacity(num_bits: usize) -> Self {
        let entries = if num_bits <= INLINE_NUM_BITS {
            Entries { inline: [0; INLINE_NUM_ENTRIES] }
        } else {
            let num_entries = num_bits.div_ceil(ENTRY_NUM_BITS);
            Entries { heap: ManuallyDrop::new(vec![0; num_entries].into_boxed_slice()) }
        };
        Self { entries, num_bits, phantom: Default::default() }
    }

    /// Whether `entries.inline` is the active union field, as opposed to `entries.heap`.
    fn is_inline(&self) -> bool {
        self.num_bits <= INLINE_NUM_BITS
    }

    fn entries(&self) -> &[Entry] {
        if self.is_inline() {
            // SAFETY: `inline` is active when is_inline()
            unsafe { &self.entries.inline }
        } else {
            // SAFETY: `heap` is active when !is_inline()
            unsafe { &self.entries.heap }
        }
    }

    fn entries_mut(&mut self) -> &mut [Entry] {
        if self.is_inline() {
            // SAFETY: `inline` is active when is_inline()
            unsafe { &mut self.entries.inline }
        } else {
            // SAFETY: `heap` is active when !is_inline()
            unsafe { &mut self.entries.heap }
        }
    }

    /// Returns whether the value was newly inserted: true if the set did not originally contain
    /// the bit, and false otherwise.
    pub fn insert(&mut self, idx: T) -> bool {
        debug_assert!(idx.into() < self.num_bits);
        let entry_idx = idx.into() / ENTRY_NUM_BITS;
        let bit_idx = idx.into() % ENTRY_NUM_BITS;
        let entry = &mut self.entries_mut()[entry_idx];
        let newly_inserted = (*entry & (1 << bit_idx)) == 0;
        *entry |= 1 << bit_idx;
        newly_inserted
    }

    /// Set all bits to 1.
    pub fn insert_all(&mut self) {
        self.entries_mut().fill(!0);
    }

    /// Clear a bit. Returns whether the bit was previously set.
    pub fn remove(&mut self, idx: T) -> bool {
        debug_assert!(idx.into() < self.num_bits);
        let entry_idx = idx.into() / ENTRY_NUM_BITS;
        let bit_idx = idx.into() % ENTRY_NUM_BITS;
        let entry = &mut self.entries_mut()[entry_idx];
        let was_set = (*entry & (1 << bit_idx)) != 0;
        *entry &= !(1 << bit_idx);
        was_set
    }

    pub fn get(&self, idx: T) -> bool {
        let entry_idx = idx.into() / ENTRY_NUM_BITS;
        let bit_idx = idx.into() % ENTRY_NUM_BITS;
        let Some(entry) = self.entries().get(entry_idx) else {
            return false;
        };
        (entry & (1 << bit_idx)) != 0
    }

    /// Whether all bits are clear.
    pub fn is_empty(&self) -> bool {
        self.iter_set_bits().next().is_none()
    }

    /// Modify `self` to only have bits set if they are also set in `other`. Returns true if `self`
    /// was modified, and false otherwise.
    /// `self` and `other` must have the same number of bits.
    pub fn intersect_with(&mut self, other: &Self) -> bool {
        assert_eq!(self.num_bits, other.num_bits);
        let mut changed = false;
        for (entry, other_entry) in self.entries_mut().iter_mut().zip(other.entries()) {
            let before = *entry;
            *entry &= other_entry;
            changed |= *entry != before;
        }
        changed
    }

    /// Modify `self` to have bits set if they are set in either `self` or `other`. Returns true if `self`
    /// was modified, and false otherwise.
    /// `self` and `other` must have the same number of bits.
    pub fn union_with(&mut self, other: &Self) -> bool {
        assert_eq!(self.num_bits, other.num_bits);
        let mut changed = false;
        for (entry, other_entry) in self.entries_mut().iter_mut().zip(other.entries()) {
            let before = *entry;
            *entry |= other_entry;
            changed |= *entry != before;
        }
        changed
    }

    /// Modify `self` to remove bits that are set in `other`. Returns true if `self`
    /// was modified, and false otherwise.
    /// `self` and `other` must have the same number of bits.
    pub fn difference_with(&mut self, other: &Self) -> bool {
        assert_eq!(self.num_bits, other.num_bits);
        let mut changed = false;
        for (entry, other_entry) in self.entries_mut().iter_mut().zip(other.entries()) {
            let before = *entry;
            *entry &= !other_entry;
            changed |= *entry != before;
        }
        changed
    }

    /// Check if two BitSets are equal.
    /// `self` and `other` must have the same number of bits.
    pub fn equals(&self, other: &Self) -> bool {
        assert_eq!(self.num_bits, other.num_bits);
        self.entries() == other.entries()
    }

    /// Returns an iterator over the indices of set bits.
    /// Only iterates over bits that are set, not all possible indices.
    pub fn iter_set_bits(&self) -> impl Iterator<Item = usize> + '_ {
        self.entries().iter().enumerate().flat_map(move |(entry_idx, &entry)| {
            let mut bits = entry;
            std::iter::from_fn(move || {
                if bits == 0 {
                    return None;
                }
                let bit_pos = bits.trailing_zeros() as usize;
                bits &= bits - 1; // Clear the lowest set bit
                Some(entry_idx * ENTRY_NUM_BITS + bit_pos)
            })
        }).filter(move |&idx| idx < self.num_bits)
    }
}

#[cfg(test)]
mod tests {
    use super::BitSet;

    #[test]
    #[should_panic]
    fn insert_over_capacity_panics() {
        let mut set = BitSet::with_capacity(0);
        set.insert(0usize);
    }

    #[test]
    fn get_over_capacity_returns_false() {
        let set = BitSet::<usize>::with_capacity(0);
        assert!(!set.get(0));
        assert!(!set.get(5000));
    }

    #[test]
    fn with_capacity_defaults_to_zero() {
        let set = BitSet::with_capacity(4);
        assert!(!set.get(0usize));
        assert!(!set.get(1usize));
        assert!(!set.get(2usize));
        assert!(!set.get(3usize));
    }

    #[test]
    fn insert_sets_bit() {
        let mut set = BitSet::with_capacity(4);
        assert!(set.insert(1usize));
        assert!(set.get(1usize));
    }

    #[test]
    fn insert_with_set_bit_returns_false() {
        let mut set = BitSet::with_capacity(4);
        assert!(set.insert(1usize));
        assert!(!set.insert(1usize));
    }

    #[test]
    fn insert_all_sets_all_bits() {
        let mut set = BitSet::with_capacity(4);
        set.insert_all();
        assert!(set.get(0usize));
        assert!(set.get(1usize));
        assert!(set.get(2usize));
        assert!(set.get(3usize));
    }

    #[test]
    #[should_panic]
    fn intersect_with_panics_with_different_num_bits() {
        let mut left: BitSet<usize> = BitSet::with_capacity(3);
        let right = BitSet::with_capacity(4);
        left.intersect_with(&right);
    }
    #[test]
    fn intersect_with_keeps_only_common_bits() {
        let mut left = BitSet::with_capacity(3);
        let mut right = BitSet::with_capacity(3);
        left.insert(0usize);
        left.insert(1usize);
        right.insert(1usize);
        right.insert(2usize);
        left.intersect_with(&right);
        assert!(!left.get(0usize));
        assert!(left.get(1usize));
        assert!(!left.get(2usize));
    }

    #[test]
    fn test_iter_set_bits() {
        let mut set: BitSet<usize> = BitSet::with_capacity(10);
        set.insert(1usize);
        set.insert(5usize);
        set.insert(9usize);

        let set_bits: Vec<usize> = set.iter_set_bits().collect();
        assert_eq!(set_bits, vec![1, 5, 9]);
    }

    #[test]
    fn test_iter_set_bits_empty() {
        let set: BitSet<usize> = BitSet::with_capacity(10);
        let set_bits: Vec<usize> = set.iter_set_bits().collect();
        assert_eq!(set_bits, vec![]);
    }

    #[test]
    fn test_iter_set_bits_all() {
        let mut set: BitSet<usize> = BitSet::with_capacity(5);
        set.insert_all();
        let set_bits: Vec<usize> = set.iter_set_bits().collect();
        assert_eq!(set_bits, vec![0, 1, 2, 3, 4]);
    }

    #[test]
    fn test_is_empty_while_progressively_removing_from_a_set() {
        let num_bits = super::INLINE_NUM_BITS + 1;
        let mut set: BitSet<usize> = BitSet::with_capacity(num_bits);
        set.insert_all();
        assert!( !set.is_empty());
        for i in 1..num_bits {
            set.remove(i);
            assert!( !set.is_empty());
        }
        set.remove(0);
        assert!(set.is_empty());
    }

    #[test]
    fn test_iter_set_bits_large() {
        let mut set: BitSet<usize> = BitSet::with_capacity(200);
        set.insert(0usize);
        set.insert(127usize);
        set.insert(128usize);
        set.insert(199usize);

        let set_bits: Vec<usize> = set.iter_set_bits().collect();
        assert_eq!(set_bits, vec![0, 127, 128, 199]);
    }

    /// The largest inline capacity and the smallest heap capacity
    const BOUNDARY_NUM_BITS: [usize; 2] = [super::INLINE_NUM_BITS, super::INLINE_NUM_BITS + 1];

    #[test]
    fn test_clone_is_independent_at_inline_boundary() {
        for num_bits in BOUNDARY_NUM_BITS {
            let last = num_bits - 1;
            let mut original: BitSet<usize> = BitSet::with_capacity(num_bits);
            original.insert(last);
            let mut copy = original.clone();
            assert!(copy.equals(&original));

            copy.insert(0);
            assert!(copy.remove(last));
            assert_eq!(original.iter_set_bits().collect::<Vec<_>>(), vec![last]);
            drop(original);
            assert_eq!(copy.iter_set_bits().collect::<Vec<_>>(), vec![0]);
        }
    }

    #[test]
    fn test_set_operations_at_inline_boundary() {
        for num_bits in BOUNDARY_NUM_BITS {
            let last = num_bits - 1;
            let mut left: BitSet<usize> = BitSet::with_capacity(num_bits);
            let mut right: BitSet<usize> = BitSet::with_capacity(num_bits);
            left.insert(0);
            right.insert(last);

            assert!(left.union_with(&right));
            assert!(!left.union_with(&right));
            assert_eq!(left.iter_set_bits().collect::<Vec<_>>(), vec![0, last]);

            assert!(left.difference_with(&right));
            assert!(!left.difference_with(&right));
            assert_eq!(left.iter_set_bits().collect::<Vec<_>>(), vec![0]);

            assert!(left.intersect_with(&right));
            assert!(!left.intersect_with(&right));
            assert!(left.is_empty());
        }
    }

    #[test]
    fn test_out_of_capacity_get_at_inline_boundary() {
        for num_bits in BOUNDARY_NUM_BITS {
            let mut set: BitSet<usize> = BitSet::with_capacity(num_bits);
            set.insert_all();
            assert!(set.get(num_bits - 1));
            assert!(!set.get(2 * super::INLINE_NUM_BITS));
            assert_eq!(set.iter_set_bits().count(), num_bits);
        }
    }
}
