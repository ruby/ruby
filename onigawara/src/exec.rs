//! The matcher: tries a plan at one place of a string after another.
//!
//! `short_search`, `short_match` and `batch` are for what takes few steps, as
//! most does. They never call back into Ruby. Where that is not enough, `search`
//! and `match_at_pos` go on for as long as it takes, and stop for a signal or a
//! timeout.

use std::cell::Cell;

use crate::ast::*;
use crate::data::*;
use crate::cache_table::MatchCacheTable;
use crate::compile::*;
use crate::enc::*;
use crate::error::*;
use crate::filter::Finder;
use crate::plan::{Entry, FIRST, Long, MAX_STEPS, NOWHERE, Offset, Op, Outcome, Plan, SOMEWHERE, Work, stack, whole_end};
use crate::syntax::*;

pub type Pos = isize;
pub const ONIG_REGION_NOTPOS: isize = -1;

/// An offset or a length within the subject as a `Pos`. A slice never
/// holds more than `isize::MAX` bytes, so it fits.
#[inline]
fn pos(p: usize) -> Pos {
    p as Pos
}

const MISMATCH: isize = ONIG_MISMATCH as isize;
const MAX_STACK_ENTRIES: usize = (256 << 20) / 40;
const MAX_MATCH_STEPS: usize = 1 << 29;

/// The registers of a match: `struct re_registers` seen from Rust.
pub struct Region<'a> {
    pub beg: &'a mut [isize],
    pub end: &'a mut [isize],
}

impl Region<'_> {
    pub fn clear(&mut self) {
        self.beg.fill(ONIG_REGION_NOTPOS);
        self.end.fill(ONIG_REGION_NOTPOS);
    }
}

/// How much a plan can put off, unless it goes on without a limit.
const MAX_PUT_OFF: usize = 8192;
/// How much of that stays for the next search.
const MAX_SPARE: usize = 512;

thread_local! {
    static STACK: Cell<Vec<Entry>> = const { Cell::new(Vec::new()) };
}

/// Runs `f` with the stack of this thread. The thread-local is not held during
/// the search, as the check for signals may switch Ruby threads, and a search
/// nested there gets one of its own.
fn with_stack<R>(f: impl FnOnce(&mut Vec<Entry>) -> R) -> R {
    let mut stack = STACK.take();
    if stack.is_empty() {
        stack.resize(32, Entry::Atomic);
    }
    let r = f(&mut stack);
    if stack.len() <= MAX_SPARE {
        STACK.set(stack);
    }
    r
}

/// A search for as long as it takes.
struct Search<'a, 's, 'c> {
    reg: &'a Regex,
    plan: &'a Plan,
    /// Only the encoding can tell where the characters of the string are.
    other: bool,
    sb: &'a [u8],
    work: Work,
    stack: &'s mut Vec<Entry>,
    /// The same for a string that is too long for that.
    huge: Vec<Entry<usize>>,
    /// Called every 128 steps. Returns 0 to go on, or the code to stop with
    /// (ONIGERR_TIMEOUT, RB_REGEXP_INTERRUPTED).
    check: &'c mut dyn FnMut() -> i32,
    steps_left: usize,
    fails: usize,
    /// A match goes on without a limit, and remembers its failures here.
    long: bool,
    steps: usize,
    table: Option<MatchCacheTable<'c>>,
}

/// Something, or the code to stop with.
type Found<T> = Result<Option<T>, isize>;

/// Takes `n` steps. A single one can be for more than 128.
fn count(steps_left: &mut usize, check: &mut dyn FnMut() -> i32, n: usize) -> Result<(), isize> {
    let old = *steps_left;
    *steps_left = old.checked_sub(n).ok_or(ONIGERR_TIMEOUT as isize)?;
    if old.div_ceil(128) != steps_left.div_ceil(128) {
        checked(check())?;
    }
    Ok(())
}

fn checked(code: i32) -> Result<(), isize> {
    if code == 0 { Ok(()) } else { Err(code as isize) }
}

impl<'a, 's, 'c> Search<'a, 's, 'c> {
    fn new(reg: &'a Regex, plan: PlanFor<'a>, sb: &'a [u8], gpos: Pos, start: usize, check: &'c mut dyn FnMut() -> i32, stack: &'s mut Vec<Entry>) -> Self {
        let PlanFor { plan, other } = plan;
        let work = Work { origin: start, other, ..Work::new(gpos, step_limit(sb.len() - start)) };
        let steps = crate::plan::STEPS + 1;
        Search { reg, plan, other, sb, work, stack, huge: vec![], check, steps_left: MAX_MATCH_STEPS, fails: 0, long: other, steps, table: None }
    }

    /// The end of the match at `at`, if there is one.
    fn try_at(&mut self, at: usize, region: &mut Option<Region<'_>>) -> Found<usize> {
        let Search { reg, plan, sb, ref mut work, ref mut stack, .. } = *self;
        if !self.long && work.spent <= steps_for(reg, at.abs_diff(work.origin), work.limit) {
            (work.steps, work.fails) = (0, 0);
            let mut outcome = crate::plan::run(reg, plan, sb, at, region, work, stack);
            while std::mem::take(&mut work.full) && stack.len() < MAX_PUT_OFF {
                stack.resize(4 * stack.len(), Entry::Atomic);
                outcome = crate::plan::run(reg, plan, sb, at, region, work, stack);
            }
            work.spent += work.steps;
            self.fails += work.fails;
            count(&mut self.steps_left, self.check, work.steps)?;
            match outcome {
                Outcome::Match(end) => return Ok(Some(end)),
                Outcome::Mismatch => return Ok(None),
                Outcome::GiveUp | Outcome::Stop(_) => {}
            }
        }
        // The rest of this search would meet the same limit.
        self.long = true;
        let Search { check, steps_left, fails, steps, table, .. } = self;
        let mut advance = |n: usize| if n == 0 { checked(check()) } else { count(steps_left, *check, n) };
        let outcome = if is_huge(sb) {
            let mut long = Long::new(table, fails, steps, &mut advance, &mut self.huge, MAX_STACK_ENTRIES);
            crate::plan::run_huge(reg, plan, sb, at, region, &mut self.work, &mut long)
        } else {
            let mut long = Long::new(table, fails, steps, &mut advance, &mut *self.stack, MAX_STACK_ENTRIES);
            crate::plan::run_long(reg, plan, sb, at, region, &mut self.work, &mut long)
        };
        match outcome {
            Outcome::Match(end) => Ok(Some(end)),
            Outcome::Mismatch => Ok(None),
            Outcome::Stop(code) => Err(code),
            Outcome::GiveUp => Err(ONIGERR_UNEXPECTED_BYTECODE as isize),
        }
    }

    /// The only place where a match can start in a search from `start` on, if
    /// that is so.
    fn only_start(&self, start: usize) -> Option<usize> {
        if self.reg.anchor & ANCHOR_BEGIN_BUF != 0 {
            Some(0)
        } else if self.reg.anchor & ANCHOR_BEGIN_POSITION != 0 {
            Some(usize::try_from(self.work.gpos).unwrap_or(usize::MAX))
        } else {
            (self.reg.anchor & ANCHOR_ANYCHAR_STAR_ML != 0).then_some(start)
        }
    }

    /// Whether a character starts at `at`.
    fn is_head(&self, at: usize) -> bool {
        if self.other { self.reg.enc.left_adjust_char_head(self.sb, 0, at, self.sb.len()) == at } else { !self.reg.enc.is_utf8() || !trails(self.sb, at) }
    }

    /// Where the first match from `start` on starts, which has to be before
    /// `range` unless that is the end of the string. The string is `valid` if that
    /// is known.
    fn forward(&mut self, start: usize, range: usize, valid: bool, region: &mut Option<Region<'_>>) -> Found<usize> {
        let (reg, plan, sb) = (self.reg, self.plan, self.sb);
        let len = sb.len();
        let within = |at: usize| (at < range || at == len && range == len) && len - at >= reg.shortest();
        if let Some(at) = self.only_start(start) {
            if at < start || !within(at) || at > start && !self.is_head(at) {
                return Ok(None);
            }
            if !self.other && !Finder::new(reg, plan, plan.make_filter(reg), sb, at).possible(at) {
                return Ok(None);
            }
            return Ok(self.try_at(at, region)?.map(|_| at));
        }
        let mut start = start;
        if reg.split && start == 0 && !self.other && len > 0 {
            if within(0) && plan.can_start(sb, 0) && self.try_at(0, region)?.is_some() {
                return Ok(Some(0));
            }
            start = char_after(reg, sb, 0);
        }
        let first = anchored_start(reg, sb, start);
        if self.other {
            return self.forward_other(first, within, valid, region);
        }
        // This search takes so long that it is worth one.
        let filter = plan.make_filter(reg);
        let mut finder = Finder::new(reg, plan, filter, sb, start);
        let Some(mut next) = filter.tail_start(sb, first, reg.enc.is_utf8()).map(|at| finder.next(at)) else { return Ok(None) };
        if finder.unsure() {
            next = next.and_then(|at| finder.check(at)).and_then(|at| finder.next(at));
        }
        while let Some(at) = next.filter(|&at| within(at)) {
            if self.try_at(at, region)?.is_some() {
                return Ok(Some(at));
            }
            if at == len {
                break;
            }
            next = finder.next_after(after(reg, plan, &self.work, sb, at));
        }
        Ok(None)
    }

    /// The same where only the encoding can tell where the characters are.
    fn forward_other(&mut self, mut at: usize, within: impl Fn(usize) -> bool, valid: bool, region: &mut Option<Region<'_>>) -> Found<usize> {
        let (reg, sb) = (self.reg, self.sb);
        let len = sb.len();
        loop {
            if let Some(class) = self.plan.head() {
                while !class.starts(sb, at) {
                    if at == len {
                        return Ok(None);
                    }
                    if !valid {
                        at += reg.enc.enclen(sb, at, len).max(1);
                        continue;
                    }
                    // What it finds may be in the middle of a character.
                    let next = class.find(sb, at).unwrap_or(len);
                    let head = reg.enc.left_adjust_char_head(sb, at, next, len);
                    at = if head == next { next } else { next.max(head + reg.enc.enclen(sb, head, len)) };
                }
            }
            if !within(at) {
                return Ok(None);
            }
            if self.try_at(at, region)?.is_some() {
                return Ok(Some(at));
            }
            if at == len {
                return Ok(None);
            }
            at += reg.enc.enclen(sb, at, len).max(1);
        }
    }

    /// Where the last match from `range` up to `start` starts.
    fn backward(&mut self, start: usize, range: usize, region: &mut Option<Region<'_>>) -> Found<usize> {
        let (reg, plan, sb) = (self.reg, self.plan, self.sb);
        let len = sb.len();
        let (mut low, mut at) = (anchored_start(reg, sb, range), start);
        if reg.anchor & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION) != 0 {
            let Some(only) = self.only_start(start).filter(|only| (low..=start).contains(only) && self.is_head(*only)) else { return Ok(None) };
            (low, at) = (only, only);
        }
        if len - at < reg.shortest() {
            at = reg.enc.left_adjust_char_head(sb, 0, len - reg.shortest(), len);
        }
        while at >= low {
            if plan.head().is_none_or(|class| class.starts(sb, at)) && self.try_at(at, region)?.is_some() {
                return Ok(Some(at));
            }
            let prev = match plan.head().filter(|_| !self.other) {
                Some(class) => class.rfind(&sb[..at], low).map(|at| reg.enc.left_adjust_char_head(sb, 0, at, len)),
                None => reg.enc.get_prev_char_head(sb, 0, at, len),
            };
            let Some(prev) = prev else { break };
            at = prev;
        }
        Ok(None)
    }
}

#[inline]
fn is_huge(sb: &[u8]) -> bool {
    sb.len() > <u32 as Offset>::MAX
}

#[inline]
fn trails(sb: &[u8], at: usize) -> bool {
    sb.get(at).is_some_and(|c| c & 0xc0 == 0x80)
}

/// Where the next match can start after there was none at `at`.
#[inline]
fn after(reg: &Regex, plan: &Plan, work: &Work, sb: &[u8], at: usize) -> usize {
    let mut s = plan.after(work, sb, at);
    while reg.enc.is_utf8() && trails(sb, s) {
        s += 1;
    }
    s
}

/// Where the character at `at` ends.
fn char_after(reg: &Regex, sb: &[u8], at: usize) -> usize {
    (at + 1..).find(|&at| !reg.enc.is_utf8() || !trails(sb, at)).unwrap_or(at + 1)
}

/// `onig_search_gpos`: positions are offsets into `sb`. The caller clears
/// `region` first, as `onig_region_resize_clear` does in C. A `range`
/// outside `sb` is cut at its ends, and the search goes backward if it is not
/// above `start`. Returns where the match starts, or any place if the option says
/// so, ONIG_MISMATCH or an error code.
#[allow(clippy::too_many_arguments)]
pub fn search(
    reg: &Regex,
    sb: &[u8],
    gpos: Pos,
    start: Pos,
    range: Pos,
    mut region: Option<Region<'_>>,
    option: u32,
    check: &mut dyn FnMut() -> i32,
    bits: Option<&mut [u8]>,
    size: Option<&mut usize>,
) -> isize {
    if option & !(RB_REG_SUBJECT_OPTION | RB_REG_ANY_PLACE_OPTION) != 0 {
        return ONIGERR_INVALID_ARGUMENT as isize;
    }
    let Some(start) = usize::try_from(start).ok().filter(|&s| s <= sb.len()) else { return MISMATCH };
    let range = usize::try_from(range).map_or(0, |r| r.min(sb.len()));
    if sb.len() - start.min(range) < reg.shortest() {
        return MISMATCH;
    }
    let valid = option & RB_REG_SUBJECT_OPTION != 0;
    let Some(plan) = plan_for(reg, sb, start, valid, option & RB_REG_ANY_PLACE_OPTION == 0, None) else { return ONIGERR_TOO_BIG_COMPILED_PROGRAM as isize };
    let table_len = || plan.plan.table_len(sb.len());
    with_stack(|stack| {
        let mut search = Search::new(reg, plan, sb, gpos, start, check, stack);
        if let Some(bits) = bits.filter(|bits| table_len() == Some(bits.len())) {
            (search.long, search.table) = (true, Some(MatchCacheTable::borrow(bits)));
        }
        let found = if range > start { search.forward(start, range, valid, &mut region) } else { search.backward(start, range, &mut region) };
        // Asks for a buffer that Ruby owns only after a search needed one.
        if let (Ok(Some(_)), Some(size)) = (found, size.filter(|size| **size == 0)) {
            if !reg.depends_on_start && search.table.is_some_and(|table| table.flat_len() > 0) {
                *size = table_len().unwrap_or(0);
            }
        }
        found.map_or_else(|code| code, |at| at.map_or(MISMATCH, pos))
    })
}

/// `onig_match`: match at `at` only, where `short_match` was not enough.
/// Returns the match length.
pub fn match_at_pos(reg: &Regex, sb: &[u8], at: Pos, mut region: Option<Region<'_>>, option: u32, check: &mut dyn FnMut() -> i32) -> isize {
    if option & !RB_REG_SUBJECT_OPTION != 0 {
        return ONIGERR_INVALID_ARGUMENT as isize;
    }
    let Some(at) = usize::try_from(at).ok().filter(|&at| at <= sb.len()) else { return MISMATCH };
    let Some(plan) = plan_for(reg, sb, at, option & RB_REG_SUBJECT_OPTION != 0, true, None) else {
        return ONIGERR_TOO_BIG_COMPILED_PROGRAM as isize;
    };
    let found = with_stack(|stack| Search::new(reg, plan, sb, pos(at), at, check, stack).try_at(at, &mut region));
    found.map_or_else(|code| code, |end| end.map_or(MISMATCH, |end| pos(end - at)))
}

/// A plan, and how it is to be used.
#[derive(Clone, Copy)]
struct PlanFor<'a> {
    plan: &'a Plan,
    /// Only the encoding can tell where the characters of the string are.
    other: bool,
}

/// The plan for a match in `sb` from `start` on, which is `valid` if that is
/// known, or for the `bytes` of a short one. Where the match is counts only if
/// `place`. None if it is too large.
#[inline]
fn plan_for<'a>(reg: &'a Regex, sb: &[u8], start: usize, valid: bool, place: bool, bytes: Option<usize>) -> Option<PlanFor<'a>> {
    // The string may be the rest of one from the middle of a character on.
    let broken = || trails(sb, 0) || trails(sb, start) || !valid && (sb.len() > 1024 || std::str::from_utf8(sb).is_err());
    if reg.enc.is_utf8() && broken() || is_huge(sb) {
        return Some(PlanFor { plan: reg.other_plan()?, other: true });
    }
    let other = crate::plan::is_other(reg.enc);
    Some(PlanFor { plan: reg.plan(place, bytes.filter(|_| !other))?, other })
}

/// The same for what the encoding is not needed for.
#[inline]
fn usable_plan<'a>(reg: &'a Regex, sb: &[u8], start: usize, valid: bool, place: bool, bytes: usize) -> Option<&'a Plan> {
    plan_for(reg, sb, start, valid, place, Some(bytes)).filter(|plan| !plan.other).map(|plan| plan.plan)
}

/// The first start from `start` on that leaves no more than a match with an
/// anchor at the end can take.
#[inline]
fn anchored_start(reg: &Regex, sb: &[u8], start: usize) -> usize {
    let s = sb.len().saturating_sub(reg.tail().saturating_add(1));
    if s <= start || reg.split && start == 0 { start } else { left_adjust(reg, sb, start, s) }
}

/// Where the character at `s` starts.
#[inline(never)]
fn left_adjust(reg: &Regex, sb: &[u8], start: usize, mut s: usize) -> usize {
    if crate::plan::is_other(reg.enc) {
        return reg.enc.left_adjust_char_head(sb, start, s, sb.len());
    }
    while s > start && reg.enc.is_utf8() && trails(sb, s) {
        s -= 1;
    }
    s
}

/// The first match from `start` on, where `lacks` does not know better, or any
/// place if there is one and no region. If that takes long, it returns the first
/// place that is left to try.
pub(crate) fn short_search(reg: &Regex, sb: &[u8], start: usize, mut region: Option<Region<'_>>) -> Result<Pos, usize> {
    const MISMATCH: Result<Pos, usize> = Ok(self::MISMATCH);
    if start > sb.len() {
        return Err(start);
    }
    let bytes = sb.len() - start;
    let plan = usable_plan(reg, sb, start, true, region.is_some(), bytes).ok_or(start)?;
    if reg.anchor & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION) != 0 {
        if !plan.can_start(sb, start) {
            return MISMATCH;
        }
        if plan.is_line() && bytes < LINE {
            return Ok(crate::plan::line(reg, plan, sb, start, start, &mut region).map_or(self::MISMATCH, |_| pos(start)));
        }
        let (mut own, mut none);
        let stack: &mut [_] = if plan.straight() { none = []; &mut none } else { own = stack::<16>(); &mut own };
        return match Runner::new(reg, plan, sb, start, stack).run_once(start, &mut region) {
            Outcome::Match(_) => Ok(pos(start)),
            Outcome::Mismatch => MISMATCH,
            Outcome::GiveUp | Outcome::Stop(_) => Err(start),
        };
    }
    let filter = plan.filter(reg, bytes);
    let mut from = start;
    let split = reg.split && start == 0 && !sb.is_empty();
    // It does not tell where else there cannot be a match.
    let line = plan.is_line() && !plan.has_lead() && bytes < LINE;
    if split && !plan.can_start(sb, 0) {
        from = char_after(reg, sb, 0);
    } else if split || plan.begins(reg, sb, start) {
        if let Some((op, grouped)) = plan.whole() {
            let limit = sb.len().min(start + 64 * MAX_STEPS);
            if let Some(end) = whole_end(reg, plan, op, sb, start, limit).filter(|&end| end < limit || limit == sb.len()) {
                set_whole(&mut region, grouped, start, end);
                return Ok(pos(start));
            }
        } else if line {
            if crate::plan::line(reg, plan, sb, start, start, &mut region).is_some() {
                return Ok(pos(start));
            }
            from = char_after(reg, sb, start);
        } else {
            let (mut own, mut none);
            let stack: &mut [_] = if plan.straight() { none = []; &mut none } else { own = stack::<16>(); &mut own };
            let mut runner = Runner::new(reg, plan, sb, start, stack);
            runner.work.limit = 256;
            match runner.run(start, &mut region) {
                Outcome::Match(_) => return Ok(pos(start)),
                Outcome::Mismatch => from = runner.after(start),
                Outcome::GiveUp | Outcome::Stop(_) => {}
            }
        }
        if !split {
            plan.set_last(NOWHERE);
        }
    }
    if sb.len() < from + reg.shortest() {
        return MISMATCH;
    }
    let first = filter.tail_start(sb, anchored_start(reg, sb, from), reg.enc.is_utf8());
    let Some(first) = first.filter(|&first| plan.last() != NOWHERE || !filter.lacks(sb, first)) else { return MISMATCH };
    let mut finder = Finder::new(reg, plan, filter, sb, from);
    let Some(mut first) = finder.next(first) else {
        plan.set_last(NOWHERE);
        return MISMATCH;
    };
    plan.set_last(SOMEWHERE);
    let found = |at: usize| {
        if at == start {
            plan.set_last(FIRST);
        }
    };
    if let Some((op, grouped)) = plan.whole() {
        loop {
            let limit = sb.len().min(first + 64 * MAX_STEPS);
            match whole_end(reg, plan, op, sb, first, limit) {
                Some(end) if end == limit && limit < sb.len() => return Err(first),
                Some(end) => {
                    found(first);
                    set_whole(&mut region, grouped, first, end);
                    return Ok(pos(first));
                }
                None => {}
            }
            let Some(next) = finder.next(first + 1) else { return MISMATCH };
            first = next;
        }
    }
    if line {
        if crate::plan::line(reg, plan, sb, start, first, &mut region).is_some() {
            found(first);
            return Ok(pos(first));
        }
        let next = char_after(reg, sb, first);
        if sb.len() < next + reg.shortest() {
            return MISMATCH;
        }
        let Some(next) = finder.next_after(next) else { return MISMATCH };
        first = next;
    }
    let (mut own, mut none);
    let stack: &mut [_] = if plan.straight() { none = []; &mut none } else { own = stack::<16>(); &mut own };
    match Runner::new(reg, plan, sb, start, stack).search(first, &mut region, &mut finder) {
        (at, Outcome::Match(_)) => {
            found(at);
            Ok(pos(at))
        }
        (_, Outcome::Mismatch) => MISMATCH,
        (at, Outcome::GiveUp | Outcome::Stop(_)) => Err(at),
    }
}

/// Runs a plan at one place after another.
struct Runner<'a> {
    reg: &'a Regex,
    plan: &'a Plan,
    sb: &'a [u8],
    work: Work,
    /// A `straight` plan needs none.
    stack: &'a mut [Entry],
    /// `stack` was too small.
    deep: bool,
    /// For `work`, unless it may end sooner.
    limit: usize,
}

impl<'a> Runner<'a> {
    #[inline]
    fn new(reg: &'a Regex, plan: &'a Plan, sb: &'a [u8], start: usize, stack: &'a mut [Entry]) -> Self {
        let limit = step_limit(sb.len() - start);
        let mut work = Work::new(pos(start), limit);
        work.origin = start;
        Runner { reg, plan, sb, work, stack, deep: false, limit }
    }

    #[inline]
    fn run(&mut self, s: usize, region: &mut Option<Region<'_>>) -> Outcome {
        if !self.deep {
            let outcome = crate::plan::run(self.reg, self.plan, self.sb, s, region, &mut self.work, self.stack);
            if !self.work.full {
                return outcome;
            }
            self.deep = true;
        }
        self.run_deep(s, region)
    }

    #[cold]
    fn run_deep(&mut self, s: usize, region: &mut Option<Region<'_>>) -> Outcome {
        with_stack(|stack| {
            loop {
                self.work.full = false;
                let outcome = crate::plan::run(self.reg, self.plan, self.sb, s, region, &mut self.work, stack);
                if !self.work.full || stack.len() >= MAX_PUT_OFF {
                    return outcome;
                }
                stack.resize(4 * stack.len(), Entry::Atomic);
            }
        })
    }

    /// Where the next match can start after there was none at `at`.
    #[inline]
    fn after(&self, at: usize) -> usize {
        after(self.reg, self.plan, &self.work, self.sb, at)
    }

    /// The match at `s` of a program that matches at one place only.
    #[inline(always)]
    fn run_once(&mut self, s: usize, region: &mut Option<Region<'_>>) -> Outcome {
        // Unless the match ends soon, first look for what it must have.
        self.work.limit = 16;
        self.work.gpos = pos(s);
        match self.run(s, region) {
            Outcome::GiveUp => {}
            outcome => return outcome,
        }
        let filter = self.plan.filter(self.reg, self.sb.len() - s);
        if !Finder::new(self.reg, self.plan, filter, self.sb, s).possible(s) {
            return Outcome::Mismatch;
        }
        self.work.limit = self.limit;
        self.run(s, region)
    }

    /// The match at `at`, which `finder` gave, or at the first place after it
    /// that has one, and where it starts.
    #[inline(never)]
    fn search(&mut self, mut at: usize, region: &mut Option<Region<'_>>, finder: &mut Finder) -> (usize, Outcome) {
        loop {
            self.work.limit = finder.first_limit().unwrap_or(self.limit);
            let mut outcome = self.run(at, region);
            if matches!(outcome, Outcome::GiveUp) && finder.unsure() {
                let Some(first) = finder.check(at).and_then(|low| finder.next(low)) else { return (at, Outcome::Mismatch) };
                at = first;
                self.work.limit = self.limit;
                outcome = self.run(at, region);
            }
            let s;
            match outcome {
                Outcome::Match(end) => return (at, Outcome::Match(end)),
                Outcome::Mismatch => {
                    s = self.after(at);
                    if s + self.reg.shortest() > self.sb.len() {
                        return (s, Outcome::Mismatch);
                    }
                    // `search` can remember failures, and stop for a signal or a
                    // timeout.
                    if self.work.steps > steps_for(self.reg, s - self.work.origin, self.limit).min(MAX_SHORT_STEPS) {
                        return (s, Outcome::GiveUp);
                    }
                }
                Outcome::GiveUp | Outcome::Stop(_) => return (at, Outcome::GiveUp),
            }
            at = match finder.next_after(s) {
                Some(at) if at + self.reg.shortest() <= self.sb.len() => at,
                _ => return (s, Outcome::Mismatch),
            };
        }
    }
}

/// How many steps a search can take without a look at the signals and the time.
const MAX_SHORT_STEPS: usize = 1 << 20;

/// How many steps a plan can take for one start in a search over `bytes` before
/// it remembers its failures.
fn step_limit(bytes: usize) -> usize {
    (4 * bytes).clamp(MAX_STEPS, 64 * MAX_STEPS)
}

/// How many it can take to get `distance` on in all.
fn steps_for(reg: &Regex, distance: usize, limit: usize) -> usize {
    (12 + 2 * reg.alternatives as usize) * distance + 4 * limit
}

/// Added to what `batch` returns if there are no more matches after those.
pub(crate) const LAST: isize = 1 << 16;

/// Finds one match after another from `start` on, up to as many as `out` has
/// room for, and returns how many. Negative if the matches of `reg` cannot be
/// found this way. It stops before an empty match unless `empty` is set, and
/// never calls back into Ruby either.
pub(crate) fn batch(reg: &Regex, sb: &[u8], start: usize, out: Region<'_>, empty: bool) -> isize {
    const NEVER: isize = -1;
    let n = reg.num_mem as usize + 1;
    if start > sb.len() || crate::plan::is_other(reg.enc) {
        return NEVER;
    }
    let Some(plan) = usable_plan(reg, sb, start, true, true, sb.len() - start) else { return 0 };
    if reg.anchor & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION) != 0 {
        let mut stack = stack::<16>();
        let mut runner = Runner::new(reg, plan, sb, start, &mut stack);
        let mut s = start;
        let mut count = 0;
        for (beg, end) in out.beg.chunks_exact_mut(n).zip(out.end.chunks_exact_mut(n)) {
            if s > sb.len() || (s > 0 && reg.anchor & ANCHOR_BEGIN_BUF != 0) || !plan.can_start(sb, s) {
                return count | LAST;
            }
            beg.fill(ONIG_REGION_NOTPOS);
            end.fill(ONIG_REGION_NOTPOS);
            let next = match runner.run_once(s, &mut Some(Region { beg, end })) {
                Outcome::Match(end) => end,
                Outcome::Mismatch => return count | LAST,
                Outcome::GiveUp | Outcome::Stop(_) => return count,
            };
            s = next;
            if beg[0] == end[0] {
                if !empty {
                    return count;
                }
                s += if next < sb.len() { reg.enc.enclen(sb, next, sb.len()) } else { 1 };
            }
            count += 1;
        }
        return count;
    }
    let filter = plan.filter(reg, sb.len() - start);
    if let Some((ranges, inside)) = plan.runs().filter(|_| !filter.rare()) {
        let mut room = out.beg.chunks_exact_mut(n).zip(out.end.chunks_exact_mut(n));
        let (mut count, mut full) = (0, false);
        ranges.runs(inside, sb, start, |beg, end| {
            let Some((begs, ends)) = room.next() else {
                full = true;
                return false;
            };
            begs.fill(pos(beg));
            ends.fill(pos(end));
            count += 1;
            true
        });
        return if full { count } else { count | LAST };
    }
    let first = filter.tail_start(sb, anchored_start(reg, sb, start), reg.enc.is_utf8());
    let Some(first) = first.filter(|&first| plan.last() != NOWHERE || !filter.lacks(sb, first)) else { return LAST };
    let mut finder = Finder::new(reg, plan, filter, sb, start);
    let first = finder.next(first);
    plan.set_last(if first.is_some() { SOMEWHERE } else { NOWHERE });
    let Some(mut at) = first else { return LAST };
    let (mut own, mut none);
    let stack: &mut [_] = if plan.straight() || plan.whole().is_some() { none = []; &mut none } else { own = stack::<16>(); &mut own };
    let mut runner = Runner::new(reg, plan, sb, start, stack);
    let mut count = 0;
    for (beg, end) in out.beg.chunks_exact_mut(n).zip(out.end.chunks_exact_mut(n)) {
        beg.fill(ONIG_REGION_NOTPOS);
        end.fill(ONIG_REGION_NOTPOS);
        let mut region = Some(Region { beg, end });
        let found = match plan.whole() {
            Some((op, grouped)) => next_whole(reg, plan, op, grouped, sb, at, &mut region, &mut finder),
            None => runner.search(at, &mut region, &mut finder).1,
        };
        let mut s = match found {
            Outcome::Match(end) => end,
            Outcome::Mismatch => return count | LAST,
            Outcome::GiveUp | Outcome::Stop(_) => return count,
        };
        if beg[0] == end[0] {
            if !empty {
                return count;
            }
            s += if s < sb.len() { reg.enc.enclen(sb, s, sb.len()) } else { 1 };
        }
        count += 1;
        runner.work.gpos = pos(s);
        finder.matched();
        if s > sb.len() || sb.len() - s < reg.shortest() {
            return count | LAST;
        }
        match finder.next(s) {
            Some(next) => at = next,
            None => return count | LAST,
        }
    }
    count
}

/// The match at `at`, or at the first place after it that has one, of a plan
/// with one operation.
#[inline]
#[allow(clippy::too_many_arguments)]
fn next_whole(
    reg: &Regex, plan: &Plan, op: Op, grouped: bool, sb: &[u8], mut at: usize, region: &mut Option<Region<'_>>, finder: &mut Finder,
) -> Outcome {
    loop {
        let limit = sb.len().min(at + 64 * MAX_STEPS);
        match whole_end(reg, plan, op, sb, at, limit) {
            Some(end) if end == limit && limit < sb.len() => return Outcome::GiveUp,
            Some(end) => {
                set_whole(region, grouped, at, end);
                return Outcome::Match(end);
            }
            None => match finder.next(at + 1) {
                Some(next) => at = next,
                None => return Outcome::Mismatch,
            },
        }
    }
}

/// The match of a plan with one operation, which is in a group if `grouped`.
#[inline]
fn set_whole(region: &mut Option<Region<'_>>, grouped: bool, at: usize, end: usize) {
    if let Some(region) = region {
        for i in 0..=usize::from(grouped) {
            (region.beg[i], region.end[i]) = (pos(at), pos(end));
        }
    }
}

/// What is left of a string has to be shorter than this for `line`, which does not
/// count its steps.
const LINE: usize = 1 << 14;

/// Whether no match can start at `at`, as far as that is known at once. It cannot
/// panic.
#[inline(always)]
pub(crate) fn misses(reg: &Regex, sb: &[u8], at: usize) -> bool {
    !reg.raw.can_start(sb, at)
}

/// The same for a search from `start` on: it can only match there, and does not,
/// or there is too little left.
#[inline(always)]
pub(crate) fn lacks(reg: &Regex, sb: &[u8], start: usize) -> bool {
    let left = sb.len().saturating_sub(start);
    left < reg.shortest()
        || reg.anchor & ANCHOR_BEGIN_BUF != 0 && start > 0
        || reg.anchor & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION) != 0 && misses(reg, sb, start)
}

/// A match at `at` only. None if that takes long.
#[inline]
pub(crate) fn short_match(reg: &Regex, sb: &[u8], valid: bool, at: usize, mut region: Option<Region<'_>>) -> Option<isize> {
    if at > 0 && reg.anchor & ANCHOR_BEGIN_BUF != 0 {
        return Some(MISMATCH);
    }
    let plan = usable_plan(reg, sb, at, valid, true, (sb.len() - at).min(64))?;
    if plan.is_line() && sb.len() - at < LINE {
        return Some(crate::plan::line(reg, plan, sb, at, at, &mut region).map_or(MISMATCH, |end| pos(end - at)));
    }
    short_match_in(reg, plan, sb, at, region)
}

#[inline(never)]
fn short_match_in(reg: &Regex, plan: &Plan, sb: &[u8], at: usize, mut region: Option<Region<'_>>) -> Option<isize> {
    const MISMATCH: Option<isize> = Some(self::MISMATCH);
    if let Some((op, grouped)) = plan.whole() {
        let limit = sb.len().min(at + 512);
        return match whole_end(reg, plan, op, sb, at, limit) {
            Some(end) if end == limit && limit < sb.len() => None,
            Some(end) => {
                set_whole(&mut region, grouped, at, end);
                Some(pos(end - at))
            }
            None => MISMATCH,
        };
    }
    let mut work = Work::new(pos(at), 128);
    let outcome = if plan.straight() {
        crate::plan::run(reg, plan, sb, at, &mut region, &mut work, &mut [])
    } else {
        crate::plan::run(reg, plan, sb, at, &mut region, &mut work, &mut stack::<8>())
    };
    match outcome {
        Outcome::Match(end) => Some(pos(end - at)),
        Outcome::Mismatch => MISMATCH,
        Outcome::GiveUp | Outcome::Stop(_) => None,
    }
}

/// `onig_is_in_code_range` over the `BBuf` layout of the operand `ranges`.
pub(crate) fn in_code_range(ranges: &[u8], code: CodePoint) -> bool {
    let r = Reader { p: ranges };
    let n = r.u32(0) as usize;
    let at = |i: usize| r.u32(4 + i * 4);
    let (mut low, mut high) = (0usize, n);
    while low < high {
        let x = (low + high) >> 1;
        if code > at(x * 2 + 1) {
            low = x + 1;
        } else {
            high = x;
        }
    }
    low < n && code >= at(low * 2)
}

impl Reader<'_> {
    #[inline]
    pub(crate) fn bitset_at(self, p: usize, c: u8) -> bool {
        let w = self.u32(p + (c as usize / 32) * 4);
        w & (1u32 << (c as u32 % 32)) != 0
    }
}

/// Where the character at `s` ends, if it is one of `op` with what follows that
/// at `p`.
#[inline]
pub(crate) fn char_step(prog: Reader, enc: Enc, op: u8, mut p: usize, sb: &[u8], s: usize) -> Option<usize> {
    let end = sb.len();
    let c = *sb.get(s)?;
    match op {
        CHAR_SET | CHAR_SET_NOT => (prog.bitset_at(p, c) == (op == CHAR_SET)).then(|| s + enc.enclen(sb, s, end)),
        CHAR_WIDE | CHAR_MIX | CHAR_WIDE_NOT | CHAR_MIX_NOT => {
            let mixed = matches!(op, CHAR_MIX | CHAR_MIX_NOT);
            let want = matches!(op, CHAR_WIDE | CHAR_MIX);
            // A character of one byte, or none at all, is looked up in the bits.
            let (code, next) = if enc.is_utf8() {
                let (code, len) = crate::utf8::decode(sb, s, end);
                if len == 1 || len == -1 || (len < -1 && s + 1 == end) {
                    return ((mixed && prog.bitset_at(p, c)) == want).then_some(s + 1);
                }
                (code, usize::try_from(len).ok().map(|len| s + len))
            } else if enc.is_mbc_head(sb, s, end) {
                let next = s + enc.enclen_approx(sb, s, end);
                (enc.mbc_to_code(sb, s, next.min(end)), (next <= end).then_some(next))
            } else {
                return ((mixed && prog.bitset_at(p, c)) == want).then_some(s + 1);
            };
            if next.is_none() && want {
                return None;
            }
            if mixed {
                p += SIZE_SET;
            }
            let ranges = prog.bytes(p + 4, usize::try_from(prog.i32(p)).ok()?);
            (in_code_range(ranges, code) == want).then_some(next.unwrap_or(end))
        }
        CHAR_ANY | CHAR_ANY_ML => {
            let next = s + enc.enclen_approx(sb, s, end);
            (next <= end && (op == CHAR_ANY_ML || !enc.is_mbc_newline(sb, s, end))).then_some(next)
        }
        CHAR_WORD | CHAR_NOT_WORD if enc.is_utf8() => {
            let (code, len) = crate::utf8::decode(sb, s, end);
            let next = if len < -1 { end } else { s + len.max(1) as usize };
            (crate::unicode::word(code) == (op == CHAR_WORD)).then_some(next)
        }
        CHAR_WORD | CHAR_NOT_WORD => (enc.is_mbc_word(sb, s, end) == (op == CHAR_WORD)).then(|| s + enc.enclen(sb, s, end)),
        CHAR_ASCII_WORD | CHAR_NOT_ASCII_WORD => {
            (enc.is_mbc_ascii_word(sb, s, end) == (op == CHAR_ASCII_WORD)).then(|| s + enc.enclen(sb, s, end))
        }
        _ => None,
    }
}

#[test]
fn steps_are_counted_alone_and_together() {
    let mut calls = 0;
    let mut check = || {
        calls += 1;
        0
    };
    let mut left = 4096 + 128;
    for n in [127, 1, 4096] {
        count(&mut left, &mut check, n).unwrap();
    }
    assert_eq!(count(&mut left, &mut check, 1), Err(ONIGERR_TIMEOUT as isize));
    assert_eq!(calls, 2);
    assert_eq!(count(&mut 1024, &mut || RB_REGEXP_INTERRUPTED, 128), Err(RB_REGEXP_INTERRUPTED as isize));
}
