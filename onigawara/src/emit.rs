//! Turns the tree of a pattern into operations. Its first searches run them as
//! they are, and the plan for more of them is made from them.

use std::ops::Range;

use crate::ast::*;
use crate::data::*;
use crate::compile::{Compiler, R};
use crate::enc::*;
use crate::error::*;
use crate::filter::{cases, fold_heads};
use crate::parser::bit_status_at;
use crate::plan::*;
use crate::set::Set;
use crate::syntax::*;

/// The operations of a repeat that are copied and not counted.
const MAX_REPEAT: usize = 24;
/// The same for what comes before a loop.
const MAX_BEFORE: usize = 16;
/// And for X of an X+.
const MAX_FIRST: usize = 8;

/// How deep the calls to groups can be and the operations before the last one
/// if they get a copy each. The recursive ones cannot.
const MAX_CALLS: u32 = 8;
const MAX_COPIES: usize = 4096;
/// The same for the bytes that they have.
const MAX_COPIED: usize = 1 << 16;

/// Not an error: the calls cannot be copies, or a `RefAt` has a new slot.
const AGAIN: i32 = i32::MIN;

/// No operation.
const NONE: u32 = u32::MAX;

/// How many classes `Code::add` has room for.
const MOST_CLASSES: usize = 192;

#[derive(Default)]
pub(crate) struct Code {
    pub ops: Vec<Op>,
    pub classes: Vec<Class>,
    /// The texts, and the characters of each class that has some which are not
    /// ASCII, but not all of them.
    pub data: Vec<u8>,
    /// See `Plan`.
    pub bounds: Vec<(u32, u32)>,
    pub counts: usize,
    pub marks: usize,
    /// The `Alt`s but those of loops.
    pub alternatives: u32,
    /// The groups for each slot of a `RefAt`.
    pub slots: Vec<Vec<i32>>,
    /// Use `Call`.
    pub recurses: bool,
    /// There is a `Ref` or a `Has`.
    pub refers: bool,
    /// Whether a loop ends can depend on its groups.
    pub changes: bool,
    /// There is a `Ref` or a `Has` in its own group.
    inner: bool,
    /// How many `Count`s and `Mark`s there can be around this place.
    count: usize,
    mark: usize,
    /// All the repeats and the loops that have them.
    repeats: usize,
    empties: usize,
    /// The groups around this place, and how many calls.
    open: Vec<u16>,
    calls: u32,
    /// Where each group starts for a `Call`.
    places: Vec<u32>,
}

impl Code {
    /// Starts with nothing but the `slots`.
    fn clear(&mut self, recurses: bool) {
        let Code { ops, classes, data, bounds, slots, open, places, .. } = std::mem::take(self);
        *self = Code { ops, classes, data, bounds, slots, open, places, recurses, ..Code::default() };
        self.ops.clear();
        self.classes.clear();
        self.data.clear();
        self.bounds.clear();
        self.open.clear();
        self.places.clear();
    }

    /// The number of `class`, if there is room for it. Some is left for what
    /// follows loops.
    pub fn add(&mut self, class: Class) -> Option<u8> {
        let i = self.classes.iter().position(|c| *c == class).unwrap_or(self.classes.len());
        if i == self.classes.len() {
            if i >= MOST_CLASSES {
                return None;
            }
            self.classes.push(class);
        }
        Some(i as u8)
    }

    /// The same for the few that do not depend on the characters in the pattern.
    fn add_common(&mut self, class: Class) -> u8 {
        self.add(class).unwrap_or_else(|| {
            self.classes.push(class);
            (self.classes.len() - 1) as u8
        })
    }

    /// Moves where the jumps in `range` go `by` operations on. They all stay in
    /// there. A `Call` has the number of a group up to the end.
    fn shift(&mut self, range: Range<usize>, by: usize) {
        for op in &mut self.ops[range] {
            if matches!(op, Op::Call(_)) {
                continue;
            }
            if let Some(to) = op.to() {
                *to += by as u32;
            }
        }
    }

    /// Puts `new` before the operations from `at` on.
    fn insert(&mut self, at: usize, new: &[Op]) {
        self.shift(at..self.ops.len(), new.len());
        self.ops.splice(at..at, new.iter().copied());
        for place in &mut self.places {
            if *place != NONE && *place as usize >= at {
                *place += new.len() as u32;
            }
        }
    }

    /// Lets the jump at `i` go to what comes next.
    fn land(&mut self, i: usize) {
        let end = self.ops.len() as u32;
        if let Some(to) = self.ops[i].to() {
            *to = end;
        }
    }
}

/// An `Alt` before it is known where it goes.
const ALT: Op = Op::Alt { here: ANY, there: ANY, to: 0 };

impl Compiler {
    /// Makes the operations for the tree at `root`.
    pub(crate) fn emit(&mut self, root: NodeId) -> R<()> {
        self.code.slots.clear();
        self.code.clear(false);
        while let Err(code) = self.emit_node(root) {
            if code != AGAIN {
                return Err(code);
            }
            self.code.clear(true);
        }
        self.push(Op::End)?;
        let code = &mut self.code;
        // Where a group ended can be read before it ends again, and `settled` has
        // to see each change. A `Has` can be before the group.
        let all = code.inner || code.changes;
        let asked: Vec<u16> = code.ops.iter().filter_map(|op| if let Op::Has { group, .. } = *op { Some(group) } else { None }).collect();
        for op in &mut code.ops {
            match op {
                Op::Open { undo, group } | Op::Close { undo, group } => *undo |= all || asked.contains(group),
                Op::Call(to) => *to = code.places[*to as usize],
                _ => {}
            }
        }
        if !code.ops.iter().any(|op| matches!(op, Op::Count(_))) {
            code.counts = 0;
        }
        if !code.ops.iter().any(|op| matches!(op, Op::Mark { .. })) {
            code.marks = 0;
        }
        Ok(())
    }

    #[inline]
    fn push(&mut self, op: Op) -> R<()> {
        if size_of::<Op>() * self.code.ops.len() + self.code.data.len() >= MAX_COMPILED_PROGRAM_SIZE {
            return Err(ONIGERR_TOO_BIG_COMPILED_PROGRAM);
        }
        self.code.ops.push(op);
        Ok(())
    }

    /// Adds a copy of the operations in `range`.
    fn copy(&mut self, range: Range<usize>) -> R<()> {
        let n = self.code.ops.len();
        for i in range.clone() {
            self.push(self.code.ops[i])?;
        }
        self.code.shift(n..n + range.len(), n - range.start);
        Ok(())
    }

    fn emit_node(&mut self, node: NodeId) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST => {
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    self.emit_node(self.ast.car(cell))?;
                }
                Ok(())
            }
            NT_ALT => self.emit_alternatives(node),
            NT_STR => self.emit_text(node),
            NT_CCLASS | NT_CTYPE | NT_CANY => match self.chars_of(node)? {
                Some(class) => self.emit_class(class),
                None => {
                    let at = self.write_code(self.ast.cclass(node).clone());
                    self.push(Op::Single(at))
                }
            },
            NT_BREF => self.emit_ref(node),
            NT_CALL => self.emit_call(node),
            NT_QTFR => self.emit_repeat(node),
            NT_ENCLOSE => self.emit_enclose(node),
            NT_ANCHOR => self.emit_anchor(node),
            _ => Err(ONIGERR_TYPE_BUG),
        }
    }

    fn emit_alternatives(&mut self, node: NodeId) -> R<()> {
        // The jumps to the end, each with the one before it up to there.
        let mut ends = NONE;
        let mut branch = Some(node);
        while let Some(cell) = branch {
            let first = self.ast.car(cell);
            branch = self.ast.cdr(cell);
            // Branches that take one character each are a class, which `Single` could not
            // have all of.
            let room = self.code.classes.len() < MOST_CLASSES;
            let mut class = if branch.is_some() && room { self.chars_of(first)? } else { None };
            let mut many = false;
            while let (Some(one), Some(next)) = (class, branch) {
                let Some(both) = self.chars_of(self.ast.car(next))?.and_then(|other| one.either(&other)) else { break };
                (class, many, branch) = (Some(both), true, self.ast.cdr(next));
            }
            let alt = self.code.ops.len();
            if branch.is_some() {
                self.push(ALT)?;
                self.code.alternatives += 1;
            }
            match class.filter(|_| many) {
                Some(class) => self.emit_class(class)?,
                None => self.emit_node(first)?,
            }
            if branch.is_some() {
                self.push(Op::Jump(ends))?;
                ends = self.code.ops.len() as u32 - 1;
                self.code.land(alt);
            }
        }
        let end = self.code.ops.len() as u32;
        while ends != NONE {
            let Op::Jump(to) = &mut self.code.ops[ends as usize] else { return Err(ONIGERR_PARSER_BUG) };
            ends = std::mem::replace(to, end);
        }
        Ok(())
    }

    /// Whether a byte below 0x80 is that character.
    fn plain(&self) -> bool {
        !is_other(self.enc) || self.enc.is_ascii_compatible()
    }

    /// Whether only the two cases of the letter `c` fold to it, or to a string
    /// that starts with it.
    fn folds_alone(&self, c: u8) -> bool {
        self.enc.ascii_only() || self.enc.is_utf8() && fold_heads(c).0 == Set::default()
    }

    fn emit_text(&mut self, node: NodeId) -> R<()> {
        let sn = self.ast.str(node);
        let fold = sn.is_ambig() && !sn.is_raw();
        let (s, plain) = (&*sn.s, self.plain());
        let ascii = plain && s.is_ascii();
        // Without letters it does not matter.
        let fold = fold && !(ascii && s.iter().all(|c| !c.is_ascii_alphabetic()));
        match *s {
            [] => return Ok(()),
            [c] if !fold => return self.push(Op::Byte(c)),
            [c] if ascii && self.folds_alone(c) => {
                if let Some(class) = self.code.add(Class::new(cases(c), NO_WIDE, false)) {
                    return self.push(Op::One(class));
                }
            }
            _ => {}
        }
        let (at, n) = (self.code.data.len() as u32, s.len());
        let one = n <= self.enc.enclen(s, 0, n);
        self.code.data.extend_from_slice(s);
        if !fold {
            // Each operation has only so many bytes.
            let most = usize::from(u16::MAX);
            for start in (0..n).step_by(most) {
                self.push(Op::Text { len: (n - start).min(most) as u16, at: at + start as u32 })?;
            }
            return Ok(());
        }
        match u16::try_from(n) {
            Ok(len) if ascii => self.push(Op::Fold { one, len, at }),
            _ if n < MAX_OPS => self.push(Op::WideFold { len: U24::new(n), at }),
            _ => Err(ONIGERR_TOO_BIG_COMPILED_PROGRAM),
        }
    }

    /// The characters that the tree at `node` takes, if it takes one and a class
    /// can have them.
    fn chars_of(&mut self, node: NodeId) -> R<Option<Class>> {
        self.check_limits()?;
        let (utf8, other, plain) = (self.enc.is_utf8(), is_other(self.enc), self.plain());
        Ok(match self.ast.ntype(node) {
            NT_STR => {
                let sn = self.ast.str(node);
                let fold = sn.is_ambig() && !sn.is_raw();
                match *sn.s {
                    [c] if c.is_ascii() && plain && (!fold || !c.is_ascii_alphabetic()) => Some(Class::new(Set::of(&[c]), NO_WIDE, false)),
                    [c] if c.is_ascii() && plain && self.folds_alone(c) => Some(Class::new(cases(c), NO_WIDE, false)),
                    [c] if !fold && !utf8 && !other => Some(Class::new(Set::of(&[c]), NO_WIDE, false)),
                    _ => None,
                }
            }
            NT_CCLASS => {
                let cc = self.ast.cclass(node);
                let mut all = Set::from(cc.bs);
                if cc.is_not() {
                    all = Set::ALL.less(all);
                }
                let some = all.and(Set::WIDE);
                let ascii = all.less(Set::WIDE);
                match (utf8, other, &cc.mbuf) {
                    (false, false, _) => Some(Class::new(all, NO_WIDE, false)),
                    (true, _, None) => (some == Set::default() || some == Set::WIDE).then(|| Class::new(all, NO_WIDE, false)),
                    (false, true, None) if plain && some == Set::default() => Some(Class::new(all, NO_WIDE, false)),
                    _ => {
                        let bytes = if plain { ascii } else { Set::default() };
                        let at = self.write_code(cc.clone());
                        Some(Class::new(bytes, self.same_code(bytes, at), false))
                    }
                }
            }
            NT_CTYPE => {
                let ct = self.ast.ctype(node);
                if ct.ctype != CTYPE_WORD {
                    return Err(ONIGERR_TYPE_BUG);
                }
                let (not, ascii) = (ct.not, ct.ascii_range);
                let bytes = if ascii || utf8 || other { Set::WORD } else { words(self.enc) };
                let bytes = if not { Set::ALL.less(bytes) } else { bytes };
                let wide = if not { NOT_WORDS } else { WORDS };
                Some(if !plain {
                    Class::new(Set::default(), if !ascii { wide } else if not { NOT_ASCII_WORDS } else { ASCII_WORDS }, false)
                } else if !ascii && (utf8 || other) {
                    Class::new(bytes.less(Set::WIDE), wide, false)
                } else if other && not {
                    Class::new(bytes.less(Set::WIDE), NOT_ASCII_WORDS, false)
                } else {
                    Class::new(bytes, NO_WIDE, false)
                })
            }
            NT_CANY => {
                let (bytes, wide) = if is_multiline(self.options) { (Set::ALL, ANYTHING) } else { (Set::ALL.less(Set::of(b"\n")), INLINE) };
                Some(match (utf8, other) {
                    (_, true) => Class::new(if plain { bytes.less(Set::WIDE) } else { Set::default() }, wide, false),
                    // That is for a string that is not valid.
                    (true, _) => Class::new(bytes, wide, false),
                    _ => Class::new(bytes, NO_WIDE, false),
                })
            }
            NT_ALT => {
                let mut all: Option<Class> = None;
                let mut branch = Some(node);
                while let Some(cell) = branch {
                    let Some(class) = self.chars_of(self.ast.car(cell))? else { return Ok(None) };
                    let Some(both) = all.map_or(Some(class), |all| all.either(&class)) else { return Ok(None) };
                    (all, branch) = (Some(both), self.ast.cdr(cell));
                }
                all
            }
            NT_LIST if self.ast.cdr(node).is_none() => self.chars_of(self.ast.car(node))?,
            NT_ENCLOSE if self.ast.enclose(node).typ == ENCLOSE_OPTION => self.in_group(node, Self::chars_of)?,
            _ => None,
        })
    }

    /// The class of the only character of the text at `node` if that is not ASCII.
    fn wide_char(&mut self, node: NodeId) -> Option<Class> {
        if self.ast.ntype(node) != NT_STR || self.ast.str(node).is_ambig() {
            return None;
        }
        let s = &*self.ast.str(node).s;
        let (enc, n) = (self.enc, s.len());
        if n < 2 || enc.enclen(s, 0, n) != n || enc.is_utf8() && std::str::from_utf8(s).is_err() {
            return None;
        }
        let code = enc.mbc_to_code(s, 0, n);
        let at = self.write_code(CClass { mbuf: Some(vec![(code, code)]), ..CClass::default() });
        Some(Class::new(Set::default(), self.same_code(Set::default(), at), false))
    }

    /// Writes the characters of `cc`, and returns where they are.
    fn write_code(&mut self, cc: CClass) -> u32 {
        let (data, not) = (&mut self.code.data, cc.is_not());
        let at = data.len() as u32;
        let Some(ranges) = &cc.mbuf else {
            data.push(if not { CHAR_SET_NOT } else { CHAR_SET });
            data.extend_from_slice(&cc.bs.to_bytes());
            return at;
        };
        if self.enc.min_len() > 1 || cc.bs.is_empty() {
            data.push(if not { CHAR_WIDE_NOT } else { CHAR_WIDE });
        } else {
            data.push(if not { CHAR_MIX_NOT } else { CHAR_MIX });
            data.extend_from_slice(&cc.bs.to_bytes());
        }
        data.reserve(8 + 8 * ranges.len());
        data.extend_from_slice(&(4 + 8 * ranges.len() as u32).to_ne_bytes());
        data.extend_from_slice(&(ranges.len() as u32).to_ne_bytes());
        for &(from, to) in ranges {
            data.extend_from_slice(&from.to_ne_bytes());
            data.extend_from_slice(&to.to_ne_bytes());
        }
        at
    }

    /// What `wide` is in the class of the characters at `at`, which are the last
    /// ones. Many patterns have the same class more than once.
    fn same_code(&mut self, bytes: Set, at: u32) -> u32 {
        let Code { classes, data, .. } = &mut self.code;
        let (before, code) = data.split_at(at as usize);
        let same = |class: &&Class| class.wide < at && class.bytes == bytes && before[class.wide as usize..].starts_with(code);
        let Some(class) = classes.iter().find(same) else { return at };
        data.truncate(at as usize);
        class.wide
    }

    fn emit_class(&mut self, class: Class) -> R<()> {
        // One byte is quicker to look at alone.
        if class.wide == NO_WIDE && class.bytes.0.iter().map(|bits| bits.count_ones()).sum::<u32>() == 1 {
            let c = class.bytes.bytes().next().unwrap_or_default();
            if c.is_ascii() || !self.enc.is_utf8() {
                return self.push(Op::Byte(c));
            }
        }
        if let Some(class) = self.code.add(class) {
            return self.push(Op::One(class));
        }
        let at = self.code.data.len() as u32;
        let code = match class.wide {
            WORDS => CHAR_WORD,
            NOT_WORDS => CHAR_NOT_WORD,
            ASCII_WORDS => CHAR_ASCII_WORD,
            NOT_ASCII_WORDS => CHAR_NOT_ASCII_WORD,
            ANYTHING => CHAR_ANY_ML,
            INLINE => CHAR_ANY,
            NO_WIDE => CHAR_SET,
            at => return self.push(Op::Single(at)),
        };
        self.code.data.push(code);
        if code == CHAR_SET {
            self.code.data.extend(class.bytes.0.iter().flat_map(|bits| [*bits as u32, (bits >> 32) as u32]).flat_map(u32::to_ne_bytes));
        }
        self.push(Op::Single(at))
    }

    /// For a reference to `group`.
    fn refer(&mut self, group: i32) -> R<u16> {
        let code = &mut self.code;
        if !(1..=self.num_mem).contains(&group) {
            return Err(ONIGERR_INVALID_BACKREF);
        }
        code.refers = true;
        code.inner |= code.recurses || code.open.contains(&(group as u16));
        Ok(group as u16)
    }

    fn emit_ref(&mut self, node: NodeId) -> R<()> {
        let br = self.ast.bref(node);
        let fold = is_ignorecase(self.options);
        let (nest, level) = (br.state & NST_NEST_LEVEL != 0, br.nest_level);
        // The last one of a name comes first.
        let groups: Vec<i32> = br.back.iter().rev().copied().collect();
        if nest {
            for &group in &groups {
                self.refer(group)?;
            }
            let slots = &mut self.code.slots;
            let slot = slots.iter().position(|slot| *slot == groups).unwrap_or(slots.len());
            if slot == slots.len() {
                slots.push(groups);
                return Err(AGAIN);
            }
            let slot = u16::try_from(slot).map_err(|_| ONIGERR_TOO_BIG_COMPILED_PROGRAM)?;
            return self.push(Op::RefAt { fold, slot, level });
        }
        if groups.len() != 1 {
            self.push(Op::Refs(u16::try_from(groups.len()).map_err(|_| ONIGERR_TOO_BIG_COMPILED_PROGRAM)?))?;
        }
        for group in groups {
            let group = self.refer(group)?;
            self.push(Op::Ref { fold, group })?;
        }
        Ok(())
    }

    fn emit_call(&mut self, node: NodeId) -> R<()> {
        let state = self.ast.call(node).state;
        let target = self.target(node)?;
        let en = self.ast.enclose(target);
        if self.code.recurses {
            return self.emit_jump_to(en.regnum);
        }
        if (state | en.state) & NST_RECURSION != 0 || self.code.calls == MAX_CALLS || self.code.ops.len() > MAX_COPIES || self.code.data.len() > MAX_COPIED {
            return Err(AGAIN);
        }
        self.code.calls += 1;
        self.in_group(target, Self::emit_node)?;
        self.code.calls -= 1;
        Ok(())
    }

    /// A `Call` of `group`.
    fn emit_jump_to(&mut self, group: i32) -> R<()> {
        let loops = (0..self.code.count as u32).chain(LEVELS..LEVELS + self.code.mark as u32);
        let levels = !self.code.slots.is_empty();
        for of in loops.clone() {
            self.push(Op::Save(of))?;
        }
        if levels {
            self.push(Op::Deeper(true))?;
        }
        self.push(Op::Call(group as u32))?;
        if levels {
            self.push(Op::Deeper(false))?;
        }
        for of in loops.rev() {
            self.push(Op::Load(of))?;
        }
        Ok(())
    }

    /// Runs `f` with the options where the group at `node` is.
    fn in_group<T>(&mut self, node: NodeId, f: fn(&mut Self, NodeId) -> R<T>) -> R<T> {
        let en = self.ast.enclose(node);
        let target = if en.typ == ENCLOSE_OPTION { en.target.ok_or(ONIGERR_PARSER_BUG)? } else { node };
        let options = std::mem::replace(&mut self.options, en.option);
        let r = f(self, target);
        self.options = options;
        r
    }

    fn emit_enclose(&mut self, node: NodeId) -> R<()> {
        let en = self.ast.enclose(node);
        let (regnum, called) = (en.regnum, en.state & NST_CALLED != 0);
        let target = en.target.ok_or(ONIGERR_PARSER_BUG)?;
        match en.typ {
            ENCLOSE_OPTION => self.in_group(node, Self::emit_node),
            ENCLOSE_MEMORY if self.code.recurses => {
                if called {
                    self.emit_jump_to(regnum)?;
                }
                let skip = self.code.ops.len();
                if called {
                    self.push(Op::Jump(0))?;
                    let i = regnum as usize;
                    if self.code.places.len() <= i {
                        self.code.places.resize(i + 1, NONE);
                    }
                    self.code.places[i] = skip as u32 + 1;
                }
                let slots: Vec<(u16, bool)> = (0..).zip(&self.code.slots).filter(|(_, groups)| groups.contains(&regnum)).map(|(slot, groups)| (slot, groups.len() > 1)).collect();
                for _ in slots.iter().filter(|(_, shared)| *shared) {
                    self.push(Op::Nest)?;
                }
                let group = regnum as u16;
                self.push(Op::Enter(group))?;
                self.emit_node(target)?;
                self.push(Op::Leave(group))?;
                for (slot, shared) in slots {
                    self.push(Op::Store { slot, shared, group })?;
                }
                if called {
                    self.push(Op::Return)?;
                    self.code.land(skip);
                }
                Ok(())
            }
            ENCLOSE_MEMORY => {
                let group = regnum as u16;
                let undo = bit_status_at(self.env.bt_mem_end, regnum);
                self.code.open.push(group);
                self.push(Op::Open { undo: bit_status_at(self.env.bt_mem_start, regnum), group })?;
                self.emit_node(target)?;
                self.push(Op::Close { undo, group })?;
                self.code.open.pop();
                Ok(())
            }
            ENCLOSE_STOP_BACKTRACK => {
                self.push(Op::Atomic)?;
                self.emit_node(target)?;
                self.push(Op::Cut)
            }
            ENCLOSE_CONDITION => {
                if self.ast.ntype(target) != NT_ALT {
                    return Err(ONIGERR_PARSER_BUG);
                }
                let yes = self.ast.car(target);
                let rest = self.ast.cdr(target).ok_or(ONIGERR_PARSER_BUG)?;
                let no = self.ast.car(rest);
                if self.ast.cdr(rest).is_some() {
                    return Err(ONIGERR_INVALID_CONDITION_PATTERN);
                }
                let group = self.refer(regnum)?;
                let alt = self.code.ops.len();
                self.push(ALT)?;
                self.push(Op::Has { group, not: false })?;
                self.emit_node(yes)?;
                let jump = self.code.ops.len();
                self.push(Op::Jump(0))?;
                self.code.land(alt);
                self.push(Op::Has { group, not: true })?;
                self.emit_node(no)?;
                self.code.land(jump);
                Ok(())
            }
            ENCLOSE_ABSENT => {
                let start = self.code.ops.len();
                self.push(Op::Absent { head: ANY, to: 0 })?;
                self.emit_node(target)?;
                self.push(Op::AbsentEnd)?;
                self.code.land(start);
                self.push(Op::Until { next: ANY, after: KEEP })
            }
            _ => Err(ONIGERR_TYPE_BUG),
        }
    }

    fn emit_anchor(&mut self, node: NodeId) -> R<()> {
        let an = self.ast.anchor(node);
        let (typ, ascii) = (an.typ, an.ascii_range);
        let op = match typ {
            ANCHOR_BEGIN_BUF => Op::Begin,
            ANCHOR_END_BUF => Op::EndText,
            ANCHOR_BEGIN_LINE => Op::BeginLine,
            ANCHOR_END_LINE => Op::EndLine,
            ANCHOR_SEMI_END_BUF => Op::LastLine,
            ANCHOR_BEGIN_POSITION => Op::BeginPosition,
            ANCHOR_KEEP => Op::Keep,
            ANCHOR_WORD_BOUND | ANCHOR_NOT_WORD_BOUND => {
                let wide = self.enc.is_utf8() || is_other(self.enc);
                let (bytes, wide) = match ascii {
                    _ if !self.plain() => (Set::default(), if ascii { ASCII_WORDS } else { WORDS }),
                    false if wide => (Set::WORD, WORDS),
                    false => (words(self.enc), NO_WIDE),
                    true => (Set::WORD, NO_WIDE),
                };
                let class = self.code.add_common(Class::new(bytes, wide, false));
                Op::Bound { class, not: typ == ANCHOR_NOT_WORD_BOUND }
            }
            ANCHOR_PREC_READ => {
                self.push(Op::Look)?;
                self.emit_node(self.target(node)?)?;
                Op::Back
            }
            ANCHOR_PREC_READ_NOT => {
                let start = self.code.ops.len();
                self.push(Op::Not(0))?;
                self.emit_node(self.target(node)?)?;
                self.push(Op::NotEnd)?;
                self.code.land(start);
                return Ok(());
            }
            ANCHOR_LOOK_BEHIND | ANCHOR_LOOK_BEHIND_NOT => return self.emit_lookbehind(node, typ == ANCHOR_LOOK_BEHIND_NOT),
            // Ruby has no syntax for these.
            ANCHOR_WORD_BEGIN | ANCHOR_WORD_END => return Err(ONIGERR_INVALID_ARGUMENT),
            _ => return Err(ONIGERR_TYPE_BUG),
        };
        self.push(op)
    }

    fn emit_lookbehind(&mut self, node: NodeId, not: bool) -> R<()> {
        let target = self.target(node)?;
        // It has to end where it began then.
        let check = self.falls_short(Some(target))?;
        let id = self.code.mark as u16;
        if check {
            self.enter_mark()?;
            self.push(Op::Mark { id, groups: false })?;
        }
        let n = u32::try_from(self.look_behind_char_len(node)?).map_err(|_| ONIGERR_INVALID_LOOK_BEHIND_PATTERN)?;
        let start = self.code.ops.len();
        if not {
            if n as usize >= MAX_OPS {
                return Err(ONIGERR_TOO_BIG_COMPILED_PROGRAM);
            }
            self.push(Op::NotBehind { n: U24::new(n as usize), to: 0 })?;
        } else {
            self.push(Op::Behind(n))?;
        }
        self.emit_node(target)?;
        if check {
            self.code.mark -= 1;
            let to = self.code.ops.len() as u32 + 2;
            self.push(Op::Same { id, groups: None, to })?;
            self.push(Op::Fail)?;
        }
        if not {
            self.push(Op::NotEnd)?;
            self.code.land(start);
        }
        Ok(())
    }

    /// For a `Mark` around what follows.
    fn enter_mark(&mut self) -> R<()> {
        let code = &mut self.code;
        code.mark += 1;
        code.marks = code.marks.max(code.mark);
        code.empties += 1;
        if code.empties > i16::MAX as usize { Err(ONIGERR_TOO_MANY_NULL_CHECK) } else { Ok(()) }
    }

    fn emit_repeat(&mut self, node: NodeId) -> R<()> {
        let qn = self.ast.qtfr(node);
        let (greedy, empty, referred) = (qn.greedy, qn.target_empty_info, qn.is_referred);
        let min = u32::try_from(qn.lower).map_err(|_| ONIGERR_PARSER_BUG)?;
        let max = if is_repeat_infinite(qn.upper) { u32::MAX } else { u32::try_from(qn.upper).map_err(|_| ONIGERR_PARSER_BUG)? };
        let target = self.target(node)?;
        if max == 0 {
            // /(?<n>..){0}/
            if referred && self.code.recurses {
                let start = self.code.ops.len();
                self.push(Op::Jump(0))?;
                self.emit_node(target)?;
                self.code.land(start);
            }
            return Ok(());
        }
        let class = match self.chars_of(target)? {
            None => self.wide_char(target),
            class => class,
        };
        if let Some(class) = class {
            if self.emit_run(class, greedy, min, max)? {
                return Ok(());
            }
        }
        let endless = max == u32::MAX;
        let start = self.code.ops.len();
        // What one of no more than one time starts with does not depend on how
        // long it is.
        let first: &[Op] = match (min == 0 && (endless || max == 1), greedy) {
            (false, _) => &[],
            (true, true) => &[ALT],
            (true, false) if endless => &[Op::Jump(0)],
            (true, false) => &[ALT, Op::Jump(0)],
        };
        for &op in first {
            self.push(op)?;
        }
        let (id, mark) = (self.code.count, self.code.mark);
        if !(endless && min <= 1 || max == 1) {
            self.code.count += 1;
            self.code.counts = self.code.counts.max(self.code.count);
        }
        // An empty time ends a loop.
        let check = empty != NQ_TARGET_ISNOT_EMPTY && max > 1;
        if check {
            self.enter_mark()?;
        }
        let body = self.code.ops.len();
        self.emit_node(target)?;
        (self.code.count, self.code.mark) = (id, mark);
        let n = self.code.ops.len() - body;
        let times = |n: usize, times: u32| n.saturating_mul(times as usize);
        let repeat = Repeat { greedy, check: check.then_some((mark as u16, empty)), body: body..body + n };
        if max == 1 {
            if min == 0 {
                self.code.alternatives += 1;
                if greedy {
                    self.code.land(start);
                } else {
                    self.code.land(start + 1);
                    if let Some(to) = self.code.ops[start].to() {
                        *to = body as u32;
                    }
                }
            }
            Ok(())
        } else if endless && min == 0 {
            self.end_loop(start, repeat)
        } else if endless && min == 1 && !greedy {
            self.end_first(repeat)
        } else if endless && min == 1 && n > MAX_FIRST {
            self.code.insert(body, &[Op::Jump(body as u32 + 2), ALT]);
            self.end_loop(body + 1, Repeat { body: body + 2..body + 2 + n, ..repeat })
        } else if endless && (min == 1 || times(n, min) <= MAX_BEFORE) {
            for _ in 1..min {
                self.copy(repeat.body.clone())?;
            }
            let start = self.code.ops.len();
            self.push(if greedy { ALT } else { Op::Jump(0) })?;
            self.copy(repeat.body.clone())?;
            self.end_loop(start, Repeat { body: start + 1..start + 1 + n, ..repeat })
        } else if !endless && (greedy && !check || min == max) && times(n + usize::from(min < max), max) <= MAX_REPEAT {
            // Copies would go on after an empty time.
            self.end_copies(repeat, min, max)
        } else {
            self.end_count(repeat, id, min, max)
        }
    }

    /// A repeat of a character of `class`, if that is one operation or two.
    fn emit_run(&mut self, class: Class, greedy: bool, min: u32, max: u32) -> R<bool> {
        let most = if max == u32::MAX { Some(NO_MAX) } else { u16::try_from(max).ok().filter(|&max| max < NO_MAX) };
        let (Some(most), Ok(least)) = (most, u16::try_from(min)) else { return Ok(false) };
        if !greedy && least < most && most != NO_MAX {
            return Ok(false);
        }
        let Some(x) = self.code.add(class) else { return Ok(false) };
        if (least, most) == (1, 1) || !greedy && least == 1 {
            self.emit_class(class)?;
        } else if greedy && least <= 1 && most == NO_MAX {
            self.push(Op::Run { class: x, min: least as u8, next: ANY, after: KEEP })?;
        } else if greedy || least > 0 {
            self.push(Op::Times { class: x, next: ANY, after: KEEP, min: least, max: if greedy { most } else { least } })?;
        }
        if !greedy && least < most {
            let skip = self.code.add_common(Class::new(Set::default(), NO_WIDE, false));
            self.push(Op::Lazy { class: x, next: ANY, skip })?;
        }
        Ok(true)
    }

    /// The `Mark` at the start of the last operations, which are the body of a
    /// repeat, and the `Same` after them. That goes past `more` operations.
    fn end_check(&mut self, body: Range<usize>, check: Option<(u16, i32)>, limited: bool, more: u32) -> R<()> {
        let Some((id, empty)) = check else { return Ok(()) };
        let groups = empty != NQ_TARGET_IS_EMPTY || self.num_mem > 0 && self.code.ops[body.clone()].contains(&Op::Look);
        self.code.changes |= groups;
        self.code.insert(body.start, &[Op::Mark { id, groups }]);
        let to = self.code.ops.len() as u32 + 1 + more;
        self.push(Op::Same { id, groups: groups.then_some(limited), to })
    }

    /// The end of X* or X*?. What is at `start` leaves it, or goes to its end if
    /// it is not greedy.
    fn end_loop(&mut self, start: usize, repeat: Repeat) -> R<()> {
        let Repeat { greedy, check, body } = repeat;
        self.end_check(body, check, false, 1)?;
        if greedy {
            self.push(Op::Jump(start as u32))?;
            self.code.land(start);
        } else {
            self.code.land(start);
            self.push(Op::Alt { here: ANY, there: ANY, to: start as u32 + 1 })?;
        }
        Ok(())
    }

    /// The end of X+?.
    fn end_first(&mut self, repeat: Repeat) -> R<()> {
        let start = repeat.body.start as u32;
        self.end_check(repeat.body, repeat.check, false, 1)?;
        self.push(Op::Alt { here: ANY, there: ANY, to: start })
    }

    /// X{min,max} as so many copies.
    fn end_copies(&mut self, repeat: Repeat, min: u32, max: u32) -> R<()> {
        let mut body = repeat.body;
        let mut alts = vec![];
        for i in 0..max {
            let start = self.code.ops.len();
            if i >= min {
                self.code.alternatives += 1;
            }
            if i == 0 {
                if min == 0 {
                    self.code.insert(body.start, &[ALT]);
                    alts.push(body.start);
                    body = body.start + 1..body.end + 1;
                }
                continue;
            }
            if i >= min {
                alts.push(start);
                self.push(ALT)?;
            }
            self.copy(body.clone())?;
        }
        for alt in alts {
            self.code.land(alt);
        }
        Ok(())
    }

    /// X{min,max} that counts.
    fn end_count(&mut self, repeat: Repeat, id: usize, min: u32, max: u32) -> R<()> {
        self.code.repeats += 1;
        if self.code.repeats > i16::MAX as usize {
            return Err(ONIGERR_TOO_BIG_COMPILED_PROGRAM);
        }
        let Repeat { greedy, check, body } = repeat;
        let id = u16::try_from(id).map_err(|_| ONIGERR_TOO_BIG_COMPILED_PROGRAM)?;
        let bounds = (min, max);
        let of = self.code.bounds.iter().position(|of| *of == bounds).unwrap_or(self.code.bounds.len());
        if of == self.code.bounds.len() {
            self.code.bounds.push(bounds);
        }
        let start = body.start;
        let first: &[Op] = match (min, greedy) {
            (1.., _) => &[Op::Count(id)],
            (_, true) => &[Op::Count(id), ALT],
            (_, false) => &[Op::Count(id), ALT, Op::Jump(0)],
        };
        self.code.insert(start, first);
        let begin = start + first.len();
        self.end_check(begin..body.end + first.len(), check, max != u32::MAX, 3)?;
        self.push(Op::Again { lazy: !greedy, id, of: of as u32 })?;
        let end = self.code.ops.len() as u32 + 2;
        let (next, other) = if greedy { (begin as u32, end) } else { (end, begin as u32) };
        self.push(Op::Alt { here: ANY, there: ANY, to: other })?;
        self.push(Op::Jump(next))?;
        if min == 0 {
            self.code.alternatives += 1;
            if greedy {
                self.code.land(start + 1);
            } else {
                self.code.land(start + 2);
                if let Some(to) = self.code.ops[start + 1].to() {
                    *to = begin as u32;
                }
            }
        }
        Ok(())
    }
}

/// A repeat whose body is there.
struct Repeat {
    greedy: bool,
    /// The number of its `Mark`, and what `target_empty_info` is.
    check: Option<(u16, i32)>,
    body: Range<usize>,
}
