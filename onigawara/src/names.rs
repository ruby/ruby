//! Named groups (the `NameTable` of regparse.c). Entries keep insertion
//! order like Ruby's st_table, which `Regexp#names` relies on.

use std::collections::HashMap;

#[derive(Clone, Debug)]
pub struct NameEntry {
    pub name: Vec<u8>,
    pub back_refs: Vec<i32>,
}

#[derive(Clone, Debug, Default)]
pub struct NameTable {
    entries: Vec<NameEntry>,
    /// Made when there are more names than `SCANNED`.
    // Most tables have none.
    #[allow(clippy::box_collection)]
    index: Option<Box<HashMap<Vec<u8>, usize>>>,
}

const SCANNED: usize = 8;

impl NameTable {
    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn entries(&self) -> &[NameEntry] {
        &self.entries
    }

    pub fn find(&self, name: &[u8]) -> Option<&NameEntry> {
        self.position(name).map(|i| &self.entries[i])
    }

    fn position(&self, name: &[u8]) -> Option<usize> {
        match &self.index {
            Some(index) => index.get(name).copied(),
            None => self.entries.iter().position(|e| e.name == name),
        }
    }

    /// Adds `backref` to `name`. Returns false when the name already has a
    /// group and `allow_multiplex` is false.
    pub fn add(&mut self, name: &[u8], backref: i32, allow_multiplex: bool) -> bool {
        let i = self.position(name).unwrap_or_else(|| {
            let i = self.entries.len();
            self.entries.push(NameEntry { name: name.to_vec(), back_refs: Vec::with_capacity(1) });
            if let Some(index) = &mut self.index {
                index.insert(name.to_vec(), i);
            } else if i == SCANNED {
                let names = self.entries.iter().enumerate().map(|(i, e)| (e.name.clone(), i));
                self.index = Some(Box::new(names.collect()));
            }
            i
        });
        let e = &mut self.entries[i];
        if !e.back_refs.is_empty() && !allow_multiplex {
            return false;
        }
        e.back_refs.push(backref);
        true
    }

    /// `onig_renumber_name_table`: `map[old] = new`.
    pub fn renumber(&mut self, map: &[i32]) {
        for e in self.entries.iter_mut() {
            for r in e.back_refs.iter_mut() {
                *r = map[*r as usize];
            }
        }
    }

    pub fn shrink(&mut self) {
        self.entries.shrink_to_fit();
    }

    pub fn memsize(&self) -> usize {
        let names = self.entries.iter().map(|e| e.name.capacity()).sum::<usize>();
        let refs = self.entries.iter().map(|e| e.back_refs.capacity() * size_of::<i32>()).sum::<usize>();
        let index = self.index.as_ref().map_or(0, |index| names + index.capacity() * size_of::<(Vec<u8>, usize)>());
        self.entries.capacity() * size_of::<NameEntry>() + names + refs + index
    }
}
