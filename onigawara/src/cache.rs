//! Patterns that were compiled more than once.
//!
//! A literal with `#{}` is compiled each time that it is evaluated, mostly
//! from the same few sources. The regexps share the operations then, and
//! what the searches made from them.

use std::sync::{Arc, Mutex};

use crate::compile::Regex;
use crate::enc::Enc;

const SETS: usize = 32;
const WAYS: usize = 2;
/// The hashes of the latest sources, to keep only what comes again.
const SEEN: usize = 512;
/// Larger patterns are not kept.
const MAX_SOURCE: usize = 1024;
const MAX_PROGRAM: usize = 4096;

/// What the operations depend on.
#[derive(Clone, Copy)]
pub(crate) struct Key<'a> {
    pub source: &'a [u8],
    pub options: u32,
    pub enc: Enc,
    /// Which warnings are wanted. A pattern that has any is not kept.
    pub flags: i32,
}

struct Entry {
    source: Box<[u8]>,
    options: u32,
    enc: Enc,
    flags: i32,
    regex: Arc<Regex>,
}

struct Cache {
    seen: [u32; SEEN],
    sets: [[Option<Box<Entry>>; WAYS]; SETS],
}

static CACHE: Mutex<Cache> = Mutex::new(Cache { seen: [0; SEEN], sets: [const { [const { None }; WAYS] }; SETS] });

impl Key<'_> {
    fn hash(&self) -> u64 {
        let mix = |hash: u64, word: u64| {
            let hash = (hash ^ word).wrapping_mul(0x9e37_79b9_7f4a_7c15);
            hash ^ (hash >> 32)
        };
        let start = mix(self.source.len() as u64, self.options.into());
        self.source.chunks(8).fold(start, |hash, bytes| {
            let word = bytes.first_chunk().map_or_else(|| bytes.iter().fold(0, |word, &c| (word << 8) | u64::from(c)), |&word| u64::from_le_bytes(word));
            mix(hash, word)
        })
    }

    fn is(&self, entry: &Entry) -> bool {
        *self.source == *entry.source && self.options == entry.options && self.flags == entry.flags && self.enc.is(entry.enc)
    }
}

/// The pattern for `key`, or else what `compile` makes, which tells whether it
/// can be kept.
pub(crate) fn get_or_compile<E>(key: Key, compile: impl FnOnce() -> Result<(Arc<Regex>, bool), E>) -> Result<Arc<Regex>, E> {
    if key.source.len() > MAX_SOURCE {
        return compile().map(|new| new.0);
    }
    let hash = key.hash();
    let set = (hash >> 32) as usize % SETS;
    let mut again = false;
    // Another thread that has it is no reason to wait.
    if let Ok(mut cache) = CACHE.try_lock() {
        let ways = &mut cache.sets[set];
        if let Some(i) = ways.iter().position(|entry| entry.as_ref().is_some_and(|entry| key.is(entry))) {
            ways[..=i].rotate_right(1);
            return Ok(ways[0].as_ref().unwrap().regex.clone());
        }
        let seen = &mut cache.seen[hash as usize % SEEN];
        again = *seen == (hash >> 32) as u32;
        *seen = (hash >> 32) as u32;
    }
    let (regex, keep) = compile()?;
    if again && keep && regex.raw.memsize() + regex.data.len() <= MAX_PROGRAM {
        let entry = Entry { source: key.source.into(), options: key.options, enc: key.enc, flags: key.flags, regex: regex.clone() };
        if let Ok(mut cache) = CACHE.try_lock() {
            let ways = &mut cache.sets[set];
            ways.rotate_right(1);
            ways[0] = Some(Box::new(entry));
        }
    }
    Ok(regex)
}
