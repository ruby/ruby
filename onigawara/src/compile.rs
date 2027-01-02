//! The compiler, ported from regcomp.c: the tree passes that run between
//! parsing and code generation (`setup_tree` and the subexpression call
//! checks), and the optimizer that picks a search strategy. Function names
//! follow the C ones. Only the configuration Ruby builds is kept (no
//! combination explosion check, `USE_OP_PUSH_OR_JUMP_EXACT` off,
//! `IS_DYNAMIC_OPTION` always 0). `emit` makes the operations.

use std::sync::Arc;

use crate::ast::*;
use crate::emit::Code;
use crate::enc::*;
use crate::error::*;
use crate::names::NameTable;
use crate::parser::{
    MAX_RESERVED_NODES, ParseSpare, ScanEnv, Warner, bit_status_at, bit_status_on_at,
    bit_status_on_at_simple, parse_make_tree, reduce_nested_quantifier, stack_exhausted,
};
use crate::plan::{Op, Plan};
use crate::syntax::*;

pub(crate) type R<T> = Result<T, i32>;

/// `ONIG_INFINITE_DISTANCE`
pub const INF: usize = usize::MAX;

const EXPAND_STRING_MAX_LENGTH: usize = 100;
const THRESHOLD_CASE_FOLD_ALT_FOR_EXPANSION: usize = 8;

const IN_ALT: i32 = 1 << 0;
const IN_NOT: i32 = 1 << 1;
const IN_VAR_REPEAT: i32 = 1 << 3;
const IN_CALL: i32 = 1 << 4;
const IN_RECCALL: i32 = 1 << 5;
const IN_LOOK_BEHIND: i32 = 1 << 6;

const RECURSION_EXIST: i32 = 1;
const RECURSION_INFINITE: i32 = 2;
const FOUND_CALLED_NODE: i32 = 1;

const ALLOWED_TYPE_IN_LB: i32 = BIT_NT_LIST
    | BIT_NT_ALT
    | BIT_NT_STR
    | BIT_NT_CCLASS
    | BIT_NT_CTYPE
    | BIT_NT_CANY
    | BIT_NT_ANCHOR
    | BIT_NT_ENCLOSE
    | BIT_NT_QTFR
    | BIT_NT_CALL;
const ALLOWED_ENCLOSE_IN_LB: i32 = ENCLOSE_MEMORY | ENCLOSE_OPTION;
const ALLOWED_ENCLOSE_IN_LB_NOT: i32 = ENCLOSE_OPTION;
const ALLOWED_ANCHOR_IN_LB: i32 = ANCHOR_LOOK_BEHIND
    | ANCHOR_LOOK_BEHIND_NOT
    | ANCHOR_BEGIN_LINE
    | ANCHOR_END_LINE
    | ANCHOR_BEGIN_BUF
    | ANCHOR_BEGIN_POSITION
    | ANCHOR_KEEP
    | ANCHOR_WORD_BOUND
    | ANCHOR_NOT_WORD_BOUND
    | ANCHOR_WORD_BEGIN
    | ANCHOR_WORD_END;
const ALLOWED_ANCHOR_IN_LB_NOT: i32 = ALLOWED_ANCHOR_IN_LB;

/// The minimum length of a subject that matches a case folded string made by
/// `expand_case_fold_make_rem_string`.  A character of the subject can fold
/// into up to `ONIGENC_MAX_COMP_CASE_FOLD_CODE_LEN` characters, e.g. U+0390
/// into U+03B9 U+0308 U+0301.
fn case_fold_rem_string_min_len(enc: Enc, s: &[u8]) -> usize {
    let n = enc.strlen(s, 0, s.len());
    enc.min_len().saturating_mul(n.div_ceil(ONIGENC_MAX_COMP_CASE_FOLD_CODE_LEN))
}

#[inline]
pub fn distance_add(d1: usize, d2: usize) -> usize {
    d1.saturating_add(d2)
}

/// `d * m`, or `INF` when it does not fit or `m` is negative.
#[inline]
pub fn distance_multiply(d: usize, m: i32) -> usize {
    usize::try_from(m).map_or(INF, |m| d.saturating_mul(m))
}

/// Why `get_char_length_tree1` found no fixed character length.
enum CharLenError {
    /// The length varies.
    VarLen,
    /// Only the top-level alternatives differ in length.
    TopAltVarLen,
    Error(i32),
}

impl From<i32> for CharLenError {
    fn from(code: i32) -> Self {
        CharLenError::Error(code)
    }
}

/// A compiled pattern.
#[derive(Clone, Debug)]
pub struct Regex {
    /// What the first searches run, and the others are made from.
    pub(crate) raw: Plan,
    /// The texts and the sets of characters of its operations.
    pub data: Box<[u8]>,
    lazy: std::sync::OnceLock<Box<Lazy>>,
    pub(crate) depends_on_start: bool,
    heat: Heat,
    /// The branches of its alternations.
    pub(crate) alternatives: u32,
    pub num_mem: i32,
    pub options: u32,
    pub enc: Enc,
    pub case_fold_flag: u32,
    pub names: Option<Box<NameTable>>,
    /// Where a match has to start or to end.
    pub anchor: i32,
    /// No match takes less bytes.
    shortest: u32,
    /// Nor more where the end of the string ends it, but for one that starts at its
    /// beginning if it is `split`.
    tail: u32,
    pub(crate) split: bool,
    /// There is less to do if only whether there is a match counts.
    brief: bool,
    pub trailing_comment: bool,
}

/// How many bytes the searches went through so far, and how much what is worth
/// making after so many takes. Many patterns are used only once.
#[derive(Debug, Default)]
struct Heat(std::sync::atomic::AtomicU32);

impl Clone for Heat {
    fn clone(&self) -> Self {
        Heat::default()
    }
}

/// How much of that a plan is worth that takes longer to make.
const PLAN_HEAT: u32 = 300;

/// What only some searches need, made by the first of them.
#[derive(Clone, Debug, Default)]
struct Lazy {
    plan: std::sync::OnceLock<Option<Box<Plan>>>,
    /// The same if only whether there is a match counts.
    brief: std::sync::OnceLock<Option<Box<Plan>>>,
    /// The first for a string in UTF-8 that may not be valid.
    other: std::sync::OnceLock<Option<Box<Plan>>>,
}

impl Regex {
    #[inline]
    pub(crate) fn shortest(&self) -> usize {
        self.shortest as usize
    }

    #[inline]
    pub(crate) fn tail(&self) -> usize {
        if self.tail == u32::MAX { INF } else { self.tail as usize }
    }

    /// Whether a search can start at a later place than the first one.
    pub(crate) fn can_start_late(&self) -> bool {
        self.anchor & ANCHOR_ANYCHAR_STAR_ML == 0
    }

    fn lazy(&self) -> &Lazy {
        self.lazy.get_or_init(Default::default)
    }

    /// Whether there was more to search than `most` bytes, with these `bytes`.
    #[cold]
    pub(crate) fn hot(&self, bytes: usize, most: u32) -> bool {
        use std::sync::atomic::Ordering::Relaxed;
        let heat = self.heat.0.load(Relaxed).saturating_add(u32::try_from(bytes + 64).unwrap_or(u32::MAX));
        self.heat.0.store(heat, Relaxed);
        heat > most
    }

    /// How to match in so many bytes, or more than it is worth to count, with or
    /// without where that is. None if that is too large.
    #[inline]
    pub(crate) fn plan(&self, place: bool, bytes: Option<usize>) -> Option<&Plan> {
        let brief = !place && self.brief;
        match self.lazy.get().and_then(|lazy| if brief { lazy.brief.get() } else { lazy.plan.get() }) {
            Some(Some(plan)) => Some(plan),
            _ => self.find_plan(brief, bytes),
        }
    }

    #[inline(never)]
    fn find_plan(&self, brief: bool, bytes: Option<usize>) -> Option<&Plan> {
        if bytes.is_some_and(|bytes| !self.hot(bytes, PLAN_HEAT)) {
            return Some(&self.raw);
        }
        let lazy = self.lazy();
        let plan = |brief| Plan::new(self, brief, crate::plan::is_other(self.enc)).map(Box::new);
        // One that refers to the groups needs them.
        (if brief { lazy.brief.get_or_init(|| plan(true)).as_deref() } else { None })
            .or_else(|| lazy.plan.get_or_init(|| plan(false)).as_deref())
    }

    /// The plan where UTF-8 may not be valid.
    pub(crate) fn other_plan(&self) -> Option<&Plan> {
        self.lazy().other.get_or_init(|| Plan::new(self, false, true).map(Box::new)).as_deref()
    }

    pub(crate) fn memsize(&self) -> usize {
        let lazy = self.lazy.get().map_or(0, |lazy| {
            size_of::<Lazy>()
                + [&lazy.plan, &lazy.brief, &lazy.other].into_iter().filter_map(|plan| plan.get()?.as_deref()).map(|plan| size_of_val(plan) + plan.memsize()).sum::<usize>()
        });
        size_of::<Self>()
            + self.raw.memsize()
            + self.data.len()
            + self.names.as_deref().map_or(0, |table| size_of_val(table) + table.memsize())
            + lazy
    }
}

#[derive(Debug)]
pub struct CompileError {
    pub code: i32,
    /// `einfo->par .. einfo->par_end`: the part of the pattern named in the message.
    pub par: Option<Vec<u8>>,
}

/// `onig_reg_init` followed by `onig_compile`, with the Ruby syntax.
pub fn compile(
    pattern: &[u8],
    option: u32,
    case_fold_flag: u32,
    enc: Enc,
    stack_limit: usize,
    warner: &mut dyn Warner,
) -> Result<Arc<Regex>, CompileError> {
    let both = ONIG_OPTION_DONT_CAPTURE_GROUP | ONIG_OPTION_CAPTURE_GROUP;
    if option & both == both {
        return Err(CompileError { code: ONIGERR_INVALID_COMBINATION_OF_OPTIONS, par: None });
    }
    let mut option = option;
    if option & ONIG_OPTION_NEGATE_SINGLELINE != 0 {
        option |= SYNTAX_RUBY.options;
        option &= !ONIG_OPTION_SINGLELINE;
    } else {
        option |= SYNTAX_RUBY.options;
    }

    let spare = SPARE.take().unwrap_or_default();
    let pr = parse_make_tree(pattern, option, case_fold_flag, enc, stack_limit, spare.parse, warner)
        .map_err(|(code, par)| CompileError { code, par })?;
    let mut c = Compiler {
        num_mem: pr.env.num_mem,
        ast: pr.ast,
        env: pr.env,
        names: pr.names,
        enc,
        options: option,
        case_fold_flag,
        code: spare.code,
    };
    let r = match c.run(pr.root) {
        Ok(root) => c.finish(root).map_err(|code| CompileError { code, par: None }),
        Err(code) => Err(CompileError { code, par: c.env.error.take() }),
    };
    c.keep_spare();
    r
}

/// What a compilation leaves to the next one on its thread: the node arena
/// and the working vectors, emptied.
#[derive(Default)]
struct Spare {
    parse: ParseSpare,
    code: Code,
}

/// Larger buffers are not kept for the next compilation.
const MAX_SPARE_DATA: usize = 16 * 1024;

thread_local! {
    static SPARE: std::cell::Cell<Option<Spare>> = const { std::cell::Cell::new(None) };
}

pub(crate) struct Compiler {
    pub ast: Ast,
    pub env: ScanEnv,
    names: NameTable,
    pub enc: Enc,
    /// `reg->options`, changed while walking `(?imx)` groups.
    pub options: u32,
    case_fold_flag: u32,
    pub num_mem: i32,
    pub code: Code,
}

impl Compiler {
    /// Makes the operations, and returns the tree that they are for.
    fn run(&mut self, root: NodeId) -> R<NodeId> {
        let mut root = root;
        if self.env.num_named > 0
            && SYNTAX_RUBY.bv(ONIG_SYN_CAPTURE_ONLY_NAMED_GROUP)
            && self.options & ONIG_OPTION_CAPTURE_GROUP == 0
        {
            if self.env.num_named != self.env.num_mem {
                root = self.disable_noname_group_capture(root)?;
            } else {
                self.numbered_ref_check(root)?;
            }
        }

        if self.env.num_call > 0 {
            self.setup_subexp_call(root)?;
            self.subexp_recursive_check_trav(root)?;
            self.subexp_inf_recursive_check_trav(root)?;
        }

        self.setup_tree(root, 0)?;

        self.emit(root)?;
        Ok(root)
    }

    /// Keeps the vectors for the next compilation, except what the few
    /// large patterns grew.
    fn keep_spare(mut self) {
        let mut nodes = std::mem::take(&mut self.ast.nodes);
        if nodes.capacity() > MAX_RESERVED_NODES {
            nodes = Vec::new();
        }
        nodes.clear();
        let mut mem_nodes = std::mem::take(&mut self.env.mem_nodes);
        mem_nodes.clear();
        let mut code = std::mem::take(&mut self.code);
        if code.data.capacity().max(8 * code.ops.capacity()) > MAX_SPARE_DATA {
            code = Code::default();
        }
        SPARE.set(Some(Spare { parse: ParseSpare { nodes, mem_nodes }, code }));
    }

    fn finish(&mut self, root: NodeId) -> R<Arc<Regex>> {
        // Ruby has no use for these.
        if is_find_condition(self.options) || is_newline_crlf(self.options) {
            return Err(ONIGERR_INVALID_ARGUMENT);
        }
        // Some were found before the case of the strings was considered.
        if self.num_mem > 0 {
            for node in &mut self.ast.nodes {
                if let Node::Enclose(en) = node {
                    en.state &= !NST_MIN_FIXED;
                }
            }
        }
        let extent = self.extent(root, self.options)?;
        let size = |n| u32::try_from(n).unwrap_or(u32::MAX);
        let data: Box<[u8]> = self.code.data[..].into();
        let depends_on_start = self.code.ops.iter().any(|op| matches!(op, Op::BeginPosition | Op::Keep));
        let raw = Plan::raw(self.enc, self.num_mem, &mut self.code, &data);
        Ok(Arc::new(Regex {
            brief: self.num_mem > 0 || raw.can_end_early() || extent.starts & ANCHOR_ANYCHAR_STAR_ML == 0 && raw.starts_with_loop(),
            raw,
            data,
            alternatives: self.code.alternatives,
            lazy: Default::default(),
            heat: Default::default(),
            depends_on_start,
            trailing_comment: self.env.trailing_comment,
            num_mem: self.num_mem,
            options: self.options,
            enc: self.enc,
            case_fold_flag: self.case_fold_flag,
            names: (!self.names.is_empty()).then(|| {
                self.names.shrink();
                Box::new(std::mem::take(&mut self.names))
            }),
            anchor: extent.starts | extent.ends,
            shortest: size(extent.min),
            tail: size(if extent.starts & ANCHOR_BEGIN_BUF != 0 && extent.ends == 0 { INF } else { extent.later() }),
            split: extent.starts & ANCHOR_BEGIN_BUF == 0 && extent.ends & ANCHOR_END_BUF_MASK == 0 && extent.late != INF,
        }))
    }

// ---- small accessors ----

    // A subexpression may be visited repeatedly even in a shallow tree.
    #[inline]
    pub(crate) fn check_limits(&self) -> R<()> {
        if stack_exhausted(self.env.stack_limit) {
            return Err(RB_REGEXP_STACK_OVERFLOW);
        }
        self.env.budget.tick()?;
        self.ast.check_size()
    }

    #[track_caller]
    pub(crate) fn target(&self, id: NodeId) -> R<NodeId> {
        self.ast.target(id).ok_or(ONIGERR_PARSER_BUG)
    }

    fn mem_node(&self, num: i32) -> R<NodeId> {
        self.env.mem_node(num).ok_or(ONIGERR_PARSER_BUG)
    }

    fn enclose_state(&self, id: NodeId) -> i32 {
        self.ast.enclose(id).state
    }

    fn set_enclose_status(&mut self, id: NodeId, f: i32) {
        self.ast.enclose_mut(id).state |= f;
    }

    fn clear_enclose_status(&mut self, id: NodeId, f: i32) {
        self.ast.enclose_mut(id).state &= !f;
    }

    fn set_error_string(&mut self, name: &[u8]) {
        self.env.error = Some(name.to_vec());
    }

    /// `onig_node_list_add`: appends a new cell holding `x` to the end of
    /// `list` and returns the new cell.
    fn list_add(&mut self, list: Option<NodeId>, x: NodeId) -> NodeId {
        let n = self.ast.new_list(x, None);
        if let Some(mut l) = list {
            while let Some(next) = self.ast.cdr(l) {
                l = next;
            }
            self.ast.set_cdr(l, Some(n));
        }
        n
    }

    /// The cars of a list or alternation, in order.
    fn cells(&self, mut node: NodeId) -> Cells {
        let mut v = Cells { inline: [0; 8], len: 0, more: Vec::new() };
        loop {
            v.push(node);
            match self.ast.cdr(node) {
                Some(n) => node = n,
                None => return v,
            }
        }
    }

    // ---- named groups (USE_NAMED_GROUP) ----

    fn noname_disable_map(&mut self, node: NodeId, map: &mut [i32], counter: &mut i32) -> R<NodeId> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    let car = self.ast.car(cell);
                    let n = self.noname_disable_map(car, map, counter)?;
                    self.ast.set_car(cell, n);
                }
            }
            NT_QTFR => {
                let old = self.target(node)?;
                let new = self.noname_disable_map(old, map, counter)?;
                self.ast.qtfr_mut(node).target = Some(new);
                if new != old && self.ast.ntype(new) == NT_QTFR {
                    reduce_nested_quantifier(&mut self.ast, node, new);
                }
            }
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                if en.typ == ENCLOSE_MEMORY {
                    if en.state & NST_NAMED_GROUP != 0 {
                        *counter += 1;
                        let regnum = en.regnum as usize;
                        map[regnum] = *counter;
                        self.ast.enclose_mut(node).regnum = *counter;
                    } else if en.regnum != 0 {
                        let t = en.target.ok_or(ONIGERR_PARSER_BUG)?;
                        self.ast.nodes[node] = Node::Freed;
                        return self.noname_disable_map(t, map, counter);
                    }
                }
                let t = self.target(node)?;
                let n = self.noname_disable_map(t, map, counter)?;
                self.ast.enclose_mut(node).target = Some(n);
            }
            NT_ANCHOR => {
                if let Some(t) = self.ast.anchor(node).target {
                    let n = self.noname_disable_map(t, map, counter)?;
                    self.ast.anchor_mut(node).target = Some(n);
                }
            }
            _ => {}
        }
        Ok(node)
    }

    fn renumber_node_backref(&mut self, node: NodeId, map: &[i32], num_mem: i32) -> R<()> {
        let bn = self.ast.bref(node);
        if bn.state & NST_NAME_REF == 0 {
            return Err(ONIGERR_NUMBERED_BACKREF_OR_CALL_NOT_ALLOWED);
        }
        let mut backs = Vec::with_capacity(bn.back.len());
        for &b in &bn.back {
            if b > num_mem {
                return Err(ONIGERR_INVALID_BACKREF);
            }
            let n = map[b as usize];
            if n > 0 {
                backs.push(n);
            }
        }
        self.ast.bref_mut(node).back = backs;
        Ok(())
    }

    fn renumber_by_map(&mut self, node: NodeId, map: &[i32], num_mem: i32) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    let car = self.ast.car(cell);
                    self.renumber_by_map(car, map, num_mem)?;
                }
            }
            NT_QTFR => {
                let t = self.target(node)?;
                self.renumber_by_map(t, map, num_mem)?;
            }
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                if en.typ == ENCLOSE_CONDITION {
                    if en.regnum > num_mem {
                        return Err(ONIGERR_INVALID_BACKREF);
                    }
                    let n = map[en.regnum as usize];
                    self.ast.enclose_mut(node).regnum = n;
                }
                let t = self.target(node)?;
                self.renumber_by_map(t, map, num_mem)?;
            }
            NT_BREF => self.renumber_node_backref(node, map, num_mem)?,
            NT_ANCHOR => {
                if let Some(t) = self.ast.anchor(node).target {
                    self.renumber_by_map(t, map, num_mem)?;
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn numbered_ref_check(&self, node: NodeId) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    self.numbered_ref_check(self.ast.car(cell))?;
                }
            }
            NT_QTFR | NT_ENCLOSE => self.numbered_ref_check(self.target(node)?)?,
            NT_BREF => {
                if self.ast.bref(node).state & NST_NAME_REF == 0 {
                    return Err(ONIGERR_NUMBERED_BACKREF_OR_CALL_NOT_ALLOWED);
                }
            }
            NT_ANCHOR => {
                if let Some(t) = self.ast.anchor(node).target {
                    self.numbered_ref_check(t)?;
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn disable_noname_group_capture(&mut self, root: NodeId) -> R<NodeId> {
        let num_mem = self.env.num_mem;
        let mut map = vec![0i32; num_mem as usize + 1];
        let mut counter = 0;
        let root = self.noname_disable_map(root, &mut map, &mut counter)?;
        self.renumber_by_map(root, &map, num_mem)?;

        let mut pos = 1;
        for (i, &new_num) in map.iter().enumerate().skip(1) {
            if new_num > 0 {
                let n = self.env.mem_nodes.get(i).copied().flatten();
                if pos < self.env.mem_nodes.len() {
                    self.env.mem_nodes[pos] = n;
                }
                pos += 1;
            }
        }

        let loc = self.env.capture_history;
        self.env.capture_history = 0;
        for i in 1..=31 {
            if bit_status_at(loc, i) {
                let n = map.get(i as usize).copied().unwrap_or(0);
                bit_status_on_at_simple(&mut self.env.capture_history, n);
            }
        }

        self.env.num_mem = self.env.num_named;
        self.num_mem = self.env.num_named;
        self.names.renumber(&map);
        Ok(root)
    }

    // ---- length analysis ----

    fn quantifiers_memory_node_info(&self, node: NodeId) -> R<i32> {
        self.check_limits()?;
        let mut r = 0;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    let v = self.quantifiers_memory_node_info(self.ast.car(cell))?;
                    if v > r {
                        r = v;
                    }
                }
            }
            NT_CALL => {
                if self.ast.call(node).state & NST_RECURSION != 0 {
                    return Ok(NQ_TARGET_IS_EMPTY_REC);
                }
                r = self.quantifiers_memory_node_info(self.target(node)?)?;
            }
            NT_QTFR => {
                if self.ast.qtfr(node).upper != 0 {
                    r = self.quantifiers_memory_node_info(self.target(node)?)?;
                }
            }
            NT_ENCLOSE => match self.ast.enclose(node).typ {
                ENCLOSE_MEMORY => return Ok(NQ_TARGET_IS_EMPTY_MEM),
                ENCLOSE_OPTION | ENCLOSE_STOP_BACKTRACK | ENCLOSE_CONDITION | ENCLOSE_ABSENT => {
                    r = self.quantifiers_memory_node_info(self.target(node)?)?;
                }
                _ => {}
            },
            _ => {}
        }
        Ok(r)
    }

    fn get_min_match_length(&mut self, node: NodeId) -> R<usize> {
        self.check_limits()?;
        let mut min = 0usize;
        match self.ast.ntype(node) {
            NT_BREF => {
                let br = self.ast.bref(node);
                if br.state & NST_RECURSION != 0 {
                    return Ok(0);
                }
                let backs = br.back.clone();
                let first = *backs.first().ok_or(ONIGERR_PARSER_BUG)?;
                if first > self.env.num_mem {
                    return Err(ONIGERR_INVALID_BACKREF);
                }
                min = self.get_min_match_length(self.mem_node(first)?)?;
                for &b in &backs[1..] {
                    if b > self.env.num_mem {
                        return Err(ONIGERR_INVALID_BACKREF);
                    }
                    let tmin = self.get_min_match_length(self.mem_node(b)?)?;
                    if min > tmin {
                        min = tmin;
                    }
                }
                if self.ast.bref(node).state & NST_FOLD_VARLEN != 0 {
                    min = min.min(self.enc.min_len());
                }
            }
            NT_CALL => {
                let t = self.target(node)?;
                if self.ast.call(node).state & NST_RECURSION != 0 {
                    let en = self.ast.enclose(t);
                    if en.state & NST_MIN_FIXED != 0 {
                        min = en.min_len;
                    }
                } else {
                    min = self.get_min_match_length(t)?;
                }
            }
            NT_LIST => {
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    let tmin = self.get_min_match_length(self.ast.car(cell))?;
                    min = distance_add(min, tmin);
                }
            }
            NT_ALT => {
                for (i, cell) in self.cells(node).into_iter().enumerate() {
                    let tmin = self.get_min_match_length(self.ast.car(cell))?;
                    if i == 0 || min > tmin {
                        min = tmin;
                    }
                }
            }
            NT_STR => {
                let sn = self.ast.str(node);
                min = if sn.is_dont_get_opt_info() {
                    case_fold_rem_string_min_len(self.enc, &sn.s)
                } else {
                    sn.s.len()
                };
            }
            NT_CTYPE | NT_CCLASS | NT_CANY => min = self.enc.min_len(),
            NT_QTFR => {
                let (lower, t) = (self.ast.qtfr(node).lower, self.target(node)?);
                if lower > 0 {
                    min = self.get_min_match_length(t)?;
                    min = distance_multiply(min, lower);
                }
            }
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                match en.typ {
                    ENCLOSE_MEMORY => {
                        if en.state & NST_MIN_FIXED != 0 {
                            min = en.min_len;
                        } else if en.state & NST_MARK1 != 0 {
                            min = 0; /* recursive */
                        } else {
                            let t = self.target(node)?;
                            self.set_enclose_status(node, NST_MARK1);
                            let r = self.get_min_match_length(t);
                            self.clear_enclose_status(node, NST_MARK1);
                            min = r?;
                            let en = self.ast.enclose_mut(node);
                            en.min_len = min;
                            en.state |= NST_MIN_FIXED;
                        }
                    }
                    ENCLOSE_OPTION | ENCLOSE_STOP_BACKTRACK | ENCLOSE_CONDITION => {
                        min = self.get_min_match_length(self.target(node)?)?;
                    }
                    _ => {}
                }
            }
            _ => {}
        }
        Ok(min)
    }

    fn get_max_match_length(&mut self, node: NodeId) -> R<usize> {
        self.check_limits()?;
        let mut max = 0usize;
        match self.ast.ntype(node) {
            NT_LIST => {
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    let tmax = self.get_max_match_length(self.ast.car(cell))?;
                    max = distance_add(max, tmax);
                }
            }
            NT_ALT => {
                for cell in self.cells(node) {
                    let tmax = self.get_max_match_length(self.ast.car(cell))?;
                    if max < tmax {
                        max = tmax;
                    }
                }
            }
            NT_STR => {
                let sn = self.ast.str(node);
                max = if sn.is_dont_get_opt_info() {
                    // Case folded: a character of the subject can be longer.
                    self.enc.max_len().saturating_mul(self.enc.strlen(&sn.s, 0, sn.s.len()))
                } else {
                    sn.s.len()
                };
            }
            NT_CCLASS if self.ast.cclass(node).mbuf.is_none() && !self.ast.cclass(node).is_not() => max = 1,
            NT_CTYPE | NT_CCLASS | NT_CANY => max = self.enc.max_len(),
            NT_BREF => {
                let br = self.ast.bref(node);
                if br.state & NST_RECURSION != 0 {
                    return Ok(INF);
                }
                for b in br.back.clone() {
                    if b > self.env.num_mem {
                        return Err(ONIGERR_INVALID_BACKREF);
                    }
                    let tmax = self.get_max_match_length(self.mem_node(b)?)?;
                    if max < tmax {
                        max = tmax;
                    }
                }
                if self.ast.bref(node).state & NST_FOLD_VARLEN != 0 {
                    max = distance_multiply(max, self.enc.max_len() as i32);
                }
            }
            NT_CALL => {
                if self.ast.call(node).state & NST_RECURSION == 0 {
                    max = self.get_max_match_length(self.target(node)?)?;
                } else {
                    max = INF;
                }
            }
            NT_QTFR => {
                let (upper, t) = (self.ast.qtfr(node).upper, self.target(node)?);
                if upper != 0 {
                    max = self.get_max_match_length(t)?;
                    if max != 0 {
                        max = if !is_repeat_infinite(upper) { distance_multiply(max, upper) } else { INF };
                    }
                }
            }
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                match en.typ {
                    ENCLOSE_ABSENT => max = INF,
                    ENCLOSE_MEMORY => {
                        if en.state & NST_MAX_FIXED != 0 {
                            max = en.max_len;
                        } else if en.state & NST_MARK1 != 0 {
                            max = INF;
                        } else {
                            let t = self.target(node)?;
                            self.set_enclose_status(node, NST_MARK1);
                            let r = self.get_max_match_length(t);
                            self.clear_enclose_status(node, NST_MARK1);
                            max = r?;
                            let en = self.ast.enclose_mut(node);
                            en.max_len = max;
                            en.state |= NST_MAX_FIXED;
                        }
                    }
                    ENCLOSE_OPTION | ENCLOSE_STOP_BACKTRACK | ENCLOSE_CONDITION => {
                        max = self.get_max_match_length(self.target(node)?)?;
                    }
                    _ => {}
                }
            }
            _ => {}
        }
        Ok(max)
    }

    /// `get_char_length_tree1`.
    fn get_char_length_tree1(&mut self, node: NodeId, level: i32) -> Result<i32, CharLenError> {
        self.check_limits()?;
        let level = level + 1;
        let mut len: i32 = 0;
        match self.ast.ntype(node) {
            NT_LIST => {
                for cell in self.cells(node) {
                    let tlen = self.get_char_length_tree1(self.ast.car(cell), level)?;
                    len = len.checked_add(tlen).ok_or(ONIGERR_INVALID_LOOK_BEHIND_PATTERN)?;
                }
            }
            NT_ALT => {
                let cells = self.cells(node);
                let tlen = self.get_char_length_tree1(self.ast.car(cells[0]), level)?;
                let mut varlen = false;
                for &cell in &cells[1..] {
                    let tlen2 = self.get_char_length_tree1(self.ast.car(cell), level)?;
                    if tlen != tlen2 {
                        varlen = true;
                    }
                }
                if varlen {
                    return Err(if level == 1 { CharLenError::TopAltVarLen } else { CharLenError::VarLen });
                }
                len = tlen;
            }
            NT_STR => {
                let s = &self.ast.str(node).s;
                let mut p = 0;
                let mut n = 0usize;
                while p < s.len() {
                    p += self.enc.enclen(s, p, s.len());
                    n += 1;
                }
                len = i32::try_from(n).map_err(|_| ONIGERR_INVALID_LOOK_BEHIND_PATTERN)?;
            }
            NT_QTFR => {
                let qn = self.ast.qtfr(node);
                if qn.lower == qn.upper {
                    let lower = qn.lower;
                    let tlen = self.get_char_length_tree1(self.target(node)?, level)?;
                    len = tlen.checked_mul(lower).ok_or(ONIGERR_INVALID_LOOK_BEHIND_PATTERN)?;
                } else {
                    return Err(CharLenError::VarLen);
                }
            }
            NT_CALL => {
                if self.ast.call(node).state & NST_RECURSION == 0 {
                    len = self.get_char_length_tree1(self.target(node)?, level)?;
                } else {
                    return Err(CharLenError::VarLen);
                }
            }
            NT_CTYPE | NT_CCLASS | NT_CANY => len = 1,
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                match en.typ {
                    ENCLOSE_MEMORY => {
                        if en.state & NST_CLEN_FIXED != 0 {
                            len = en.char_len;
                        } else {
                            len = self.get_char_length_tree1(self.target(node)?, level)?;
                            let en = self.ast.enclose_mut(node);
                            en.char_len = len;
                            en.state |= NST_CLEN_FIXED;
                        }
                    }
                    ENCLOSE_OPTION | ENCLOSE_STOP_BACKTRACK | ENCLOSE_CONDITION => {
                        len = self.get_char_length_tree1(self.target(node)?, level)?;
                    }
                    _ => {}
                }
            }
            NT_ANCHOR => {}
            _ => return Err(CharLenError::VarLen),
        }
        Ok(len)
    }

    fn get_char_length_tree(&mut self, node: NodeId) -> Result<i32, CharLenError> {
        self.get_char_length_tree1(node, 0)
    }

    fn check_type_tree(&self, node: NodeId, type_mask: i32, enclose_mask: i32, anchor_mask: i32) -> R<i32> {
        self.check_limits()?;
        let typ = self.ast.ntype(node);
        if ntype2bit(typ) & type_mask == 0 {
            return Ok(1);
        }
        let mut r = 0;
        match typ {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    r = self.check_type_tree(self.ast.car(cell), type_mask, enclose_mask, anchor_mask)?;
                    if r != 0 {
                        break;
                    }
                }
            }
            NT_QTFR => r = self.check_type_tree(self.target(node)?, type_mask, enclose_mask, anchor_mask)?,
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                if en.typ & enclose_mask == 0 {
                    return Ok(1);
                }
                r = self.check_type_tree(self.target(node)?, type_mask, enclose_mask, anchor_mask)?;
            }
            NT_ANCHOR => {
                let an = self.ast.anchor(node);
                if an.typ & anchor_mask == 0 {
                    return Ok(1);
                }
                if let Some(t) = an.target {
                    r = self.check_type_tree(t, type_mask, enclose_mask, anchor_mask)?;
                }
            }
            _ => {}
        }
        Ok(r)
    }

    // ---- subexpression calls (USE_SUBEXP_CALL) ----

    fn is_lookaround(typ: i32) -> bool {
        matches!(typ, ANCHOR_PREC_READ | ANCHOR_PREC_READ_NOT | ANCHOR_LOOK_BEHIND | ANCHOR_LOOK_BEHIND_NOT)
    }

    fn subexp_inf_recursive_check(&mut self, node: NodeId, head: bool) -> R<i32> {
        self.check_limits()?;
        let mut head = head;
        let mut r = 0;
        match self.ast.ntype(node) {
            NT_LIST => {
                for cell in self.cells(node) {
                    let car = self.ast.car(cell);
                    let ret = self.subexp_inf_recursive_check(car, head)?;
                    if ret == RECURSION_INFINITE {
                        return Ok(ret);
                    }
                    r |= ret;
                    if head {
                        let min = self.get_min_match_length(car)?;
                        if min != 0 {
                            head = false;
                        }
                    }
                }
            }
            NT_ALT => {
                r = RECURSION_EXIST;
                for cell in self.cells(node) {
                    let ret = self.subexp_inf_recursive_check(self.ast.car(cell), head)?;
                    if ret == RECURSION_INFINITE {
                        return Ok(ret);
                    }
                    r &= ret;
                }
            }
            NT_QTFR => {
                r = self.subexp_inf_recursive_check(self.target(node)?, head)?;
                if r == RECURSION_EXIST && self.ast.qtfr(node).lower == 0 {
                    r = 0;
                }
            }
            NT_ANCHOR => {
                if Self::is_lookaround(self.ast.anchor(node).typ) {
                    r = self.subexp_inf_recursive_check(self.target(node)?, head)?;
                }
            }
            NT_CALL => r = self.subexp_inf_recursive_check(self.target(node)?, head)?,
            NT_ENCLOSE => {
                let st = self.enclose_state(node);
                if st & NST_MARK2 != 0 {
                    return Ok(0);
                } else if st & NST_MARK1 != 0 {
                    return Ok(if !head { RECURSION_EXIST } else { RECURSION_INFINITE });
                } else {
                    let t = self.target(node)?;
                    self.set_enclose_status(node, NST_MARK2);
                    let ret = self.subexp_inf_recursive_check(t, head);
                    self.clear_enclose_status(node, NST_MARK2);
                    r = ret?;
                }
            }
            _ => {}
        }
        Ok(r)
    }

    fn subexp_inf_recursive_check_trav(&mut self, node: NodeId) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    self.subexp_inf_recursive_check_trav(self.ast.car(cell))?;
                }
            }
            NT_QTFR => self.subexp_inf_recursive_check_trav(self.target(node)?)?,
            NT_ANCHOR => {
                if Self::is_lookaround(self.ast.anchor(node).typ) {
                    self.subexp_inf_recursive_check_trav(self.target(node)?)?;
                }
            }
            NT_ENCLOSE => {
                let t = self.target(node)?;
                if self.enclose_state(node) & NST_RECURSION != 0 {
                    self.set_enclose_status(node, NST_MARK1);
                    if self.subexp_inf_recursive_check(t, true)? > 0 {
                        return Err(ONIGERR_NEVER_ENDING_RECURSION);
                    }
                    self.clear_enclose_status(node, NST_MARK1);
                }
                self.subexp_inf_recursive_check_trav(t)?;
            }
            _ => {}
        }
        Ok(())
    }

    fn subexp_recursive_check(&mut self, node: NodeId) -> R<i32> {
        self.check_limits()?;
        let mut r = 0;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    r |= self.subexp_recursive_check(self.ast.car(cell))?;
                }
            }
            NT_QTFR => r = self.subexp_recursive_check(self.target(node)?)?,
            NT_ANCHOR => {
                if Self::is_lookaround(self.ast.anchor(node).typ) {
                    r = self.subexp_recursive_check(self.target(node)?)?;
                }
            }
            NT_CALL => {
                r = self.subexp_recursive_check(self.target(node)?)?;
                if r != 0 {
                    self.ast.call_mut(node).state |= NST_RECURSION;
                }
            }
            NT_ENCLOSE => {
                let st = self.enclose_state(node);
                if st & NST_MARK2 != 0 {
                    return Ok(0);
                } else if st & NST_MARK1 != 0 {
                    return Ok(1); /* recursion */
                } else {
                    let t = self.target(node)?;
                    self.set_enclose_status(node, NST_MARK2);
                    let ret = self.subexp_recursive_check(t);
                    self.clear_enclose_status(node, NST_MARK2);
                    r = ret?;
                }
            }
            _ => {}
        }
        Ok(r)
    }

    fn subexp_recursive_check_trav(&mut self, node: NodeId) -> R<i32> {
        self.check_limits()?;
        let mut r = 0;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    let ret = self.subexp_recursive_check_trav(self.ast.car(cell))?;
                    if ret == FOUND_CALLED_NODE {
                        r = FOUND_CALLED_NODE;
                    }
                }
            }
            NT_QTFR => {
                r = self.subexp_recursive_check_trav(self.target(node)?)?;
                let qn = self.ast.qtfr_mut(node);
                if qn.upper == 0 && r == FOUND_CALLED_NODE {
                    qn.is_referred = true;
                }
            }
            NT_ANCHOR => {
                if Self::is_lookaround(self.ast.anchor(node).typ) {
                    r = self.subexp_recursive_check_trav(self.target(node)?)?;
                }
            }
            NT_ENCLOSE => {
                let t = self.target(node)?;
                let st = self.enclose_state(node);
                if st & NST_RECURSION == 0 && st & NST_CALLED != 0 {
                    self.set_enclose_status(node, NST_MARK1);
                    let ret = self.subexp_recursive_check(t);
                    self.clear_enclose_status(node, NST_MARK1);
                    if ret? != 0 {
                        self.set_enclose_status(node, NST_RECURSION);
                    }
                }
                r = self.subexp_recursive_check_trav(t)?;
                if self.enclose_state(node) & NST_CALLED != 0 {
                    r |= FOUND_CALLED_NODE;
                }
            }
            _ => {}
        }
        Ok(r)
    }

    fn setup_subexp_call(&mut self, node: NodeId) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    self.setup_subexp_call(self.ast.car(cell))?;
                }
            }
            NT_QTFR | NT_ENCLOSE => self.setup_subexp_call(self.target(node)?)?,
            NT_CALL => {
                let cn = self.ast.call(node);
                let name = cn.name.clone();
                let gnum = cn.group_num;
                let group_num = if gnum != 0 {
                    if self.env.num_named > 0
                        && SYNTAX_RUBY.bv(ONIG_SYN_CAPTURE_ONLY_NAMED_GROUP)
                        && self.env.option & ONIG_OPTION_CAPTURE_GROUP == 0
                    {
                        return Err(ONIGERR_NUMBERED_BACKREF_OR_CALL_NOT_ALLOWED);
                    }
                    if gnum > self.env.num_mem {
                        self.set_error_string(&name);
                        return Err(ONIGERR_UNDEFINED_GROUP_REFERENCE);
                    }
                    gnum
                } else if name.is_empty() {
                    gnum
                } else {
                    let refs = match self.names.find(&name) {
                        Some(e) if !e.back_refs.is_empty() => e.back_refs.clone(),
                        _ => {
                            self.set_error_string(&name);
                            return Err(ONIGERR_UNDEFINED_NAME_REFERENCE);
                        }
                    };
                    if refs.len() > 1 && !SYNTAX_RUBY.bv(ONIG_SYN_ALLOW_MULTIPLEX_DEFINITION_NAME_CALL) {
                        self.set_error_string(&name);
                        return Err(ONIGERR_MULTIPLEX_DEFINITION_NAME_CALL);
                    }
                    refs[0]
                };
                let target = match self.env.mem_node(group_num) {
                    Some(t) => t,
                    None => {
                        self.set_error_string(&name);
                        return Err(ONIGERR_UNDEFINED_NAME_REFERENCE);
                    }
                };
                let cn = self.ast.call_mut(node);
                cn.group_num = group_num;
                cn.target = Some(target);
                self.set_enclose_status(target, NST_CALLED);
                bit_status_on_at(&mut self.env.bt_mem_start, group_num);
            }
            NT_ANCHOR => {
                if Self::is_lookaround(self.ast.anchor(node).typ) {
                    self.setup_subexp_call(self.target(node)?)?;
                }
            }
            _ => {}
        }
        Ok(())
    }

    // ---- setup_tree ----

    /// (?<=A|B) ==> (?<=A)|(?<=B)
    /// (?<!A|B) ==> (?<!A)(?<!B)
    fn divide_look_behind_alternatives(&mut self, node: NodeId) -> R<()> {
        let anc_type = self.ast.anchor(node).typ;
        let head = self.target(node)?;
        let np = self.ast.car(head);
        self.ast.swap(node, head);
        self.ast.set_car(node, head);
        self.ast.anchor_mut(head).target = Some(np);

        let mut np = node;
        while let Some(next) = self.ast.cdr(np) {
            np = next;
            let insert_node = self.ast.new_anchor(anc_type);
            let car = self.ast.car(np);
            self.ast.anchor_mut(insert_node).target = Some(car);
            self.ast.set_car(np, insert_node);
        }

        if anc_type == ANCHOR_LOOK_BEHIND_NOT {
            let mut np = Some(node);
            while let Some(n) = np {
                let (car, cdr) = (self.ast.car(n), self.ast.cdr(n));
                self.ast.nodes[n] = Node::List { car, cdr }; /* alt -> list */
                np = cdr;
            }
        }
        Ok(())
    }

    fn setup_look_behind(&mut self, node: NodeId) -> R<()> {
        let t = self.target(node)?;
        match self.get_char_length_tree(t) {
            Ok(len) => {
                self.ast.anchor_mut(node).char_len = len;
                Ok(())
            }
            Err(CharLenError::VarLen) => Err(ONIGERR_INVALID_LOOK_BEHIND_PATTERN),
            Err(CharLenError::TopAltVarLen) => {
                if SYNTAX_RUBY.bv(ONIG_SYN_DIFFERENT_LEN_ALT_LOOK_BEHIND) {
                    self.divide_look_behind_alternatives(node)
                } else {
                    Err(ONIGERR_INVALID_LOOK_BEHIND_PATTERN)
                }
            }
            Err(CharLenError::Error(e)) => Err(e),
        }
    }

    fn update_string_node_case_fold(&mut self, node: NodeId) {
        let s = std::mem::take(&mut self.ast.str_mut(node).s);
        let mut out = Bytes::default();
        let mut p = 0;
        if self.enc.is_utf8() {
            while p < s.len() {
                out.extend_from_slice(crate::unicode::fold(&s, &mut p));
            }
        } else {
            let mut buf = [0u8; ONIGENC_MBC_CASE_FOLD_MAXLEN];
            while p < s.len() {
                let n = self.enc.mbc_case_fold(self.case_fold_flag, &s, &mut p, s.len(), &mut buf);
                out.extend_from_slice(&buf[..n]);
            }
        }
        // onig_node_str_set clears the flags too.
        let sn = self.ast.str_mut(node);
        sn.s = out;
        sn.flag = 0;
    }

    fn expand_case_fold_make_rem_string(&mut self, s: &[u8]) -> NodeId {
        let node = self.ast.new_str(s);
        self.update_string_node_case_fold(node);
        self.ast.str_mut(node).flag |= NSTR_AMBIG | NSTR_DONT_GET_OPT_INFO;
        node
    }

    fn expand_case_fold_string_alt(
        &mut self,
        items: &[CaseFoldCodeItem],
        s: &[u8],
        p: usize,
        slen: usize,
    ) -> R<(NodeId, bool)> {
        let end = s.len();
        let varlen = items.iter().any(|it| usize::try_from(it.byte_len) != Ok(slen));

        let snode = self.ast.new_str(&s[p..p + slen]);
        let mut anode = self.ast.new_alt(snode, None);
        let (rnode, mut var_anode) = if varlen {
            let xnode = self.ast.new_list(anode, None);
            let va = self.ast.new_alt(xnode, None);
            (va, Some(va))
        } else {
            (anode, None)
        };

        for item in items {
            let mut buf = [0; 3 * ONIGENC_CODE_TO_MBC_MAXLEN];
            let mut used = 0;
            for &code in &item.code[..usize::try_from(item.code_len).unwrap_or(0)] {
                let dst = &mut buf[used..used + ONIGENC_CODE_TO_MBC_MAXLEN];
                let len = self.enc.code_to_mbc(code, dst.try_into().unwrap());
                used += usize::try_from(len).map_err(|_| len)?;
            }
            let bytes = Bytes::from(&buf[..used]);
            let snode = self.ast.add(Node::Str(StrNode { s: bytes, flag: 0 }));

            let byte_len = usize::try_from(item.byte_len).unwrap_or(0);
            if byte_len != slen {
                let q = p + byte_len;
                let car = if q < end {
                    let rem = self.expand_case_fold_make_rem_string(&s[q..end]);
                    let xnode = self.list_add(None, snode);
                    self.list_add(Some(xnode), rem);
                    xnode
                } else {
                    snode
                };
                let an = self.ast.new_alt(car, None);
                let va = var_anode.ok_or(ONIGERR_PARSER_BUG)?;
                self.ast.set_cdr(va, Some(an));
                var_anode = Some(an);
            } else {
                let an = self.ast.new_alt(snode, None);
                self.ast.set_cdr(anode, Some(an));
                anode = an;
            }
        }
        Ok((rnode, varlen))
    }

    fn expand_case_fold_string(&mut self, node: NodeId, state: i32) -> R<()> {
        let sn = self.ast.str(node);
        if sn.is_ambig() || sn.s.is_empty() {
            return Ok(());
        }
        let s = sn.s.clone();
        let end = s.len();
        let is_in_look_behind = state & IN_LOOK_BEHIND != 0;

        let mut top_root: Option<NodeId> = None;
        let mut root: Option<NodeId> = None;
        let mut prev_node: Option<NodeId> = None;
        let mut snode: Option<NodeId> = None;
        let mut alt_num: usize = 1;
        let mut p = 0;
        let mut items = [CaseFoldCodeItem::default(); ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM];
        while p < end {
            let fixed = if self.enc.is_utf8() { crate::unicode::fixed_fold(&s[p..]) } else { None };
            let n = if fixed.is_some() {
                0
            } else {
                self.enc.get_case_fold_codes_by_str(self.case_fold_flag, &s, p, end, &mut items)
            };
            let n = usize::try_from(n).map_err(|_| n)?;
            let items = &items[..n];
            let len = fixed.map_or_else(|| self.enc.enclen(&s, p, end), <[u8]>::len);

            let varlen = items.iter().any(|it| {
                usize::try_from(it.byte_len) != Ok(len)
                    || it.code_len != 1
                    || usize::try_from(self.enc.code_to_mbclen(it.code[0])) != Ok(len)
            });
            if !varlen || is_in_look_behind {
                let sn = match snode {
                    Some(sn) => sn,
                    None => {
                        if root.is_none() {
                            if let Some(pn) = prev_node {
                                let l = self.list_add(None, pn);
                                top_root = Some(l);
                                root = Some(l);
                            }
                        }
                        let sn = self.ast.new_str(&[]);
                        prev_node = Some(sn);
                        snode = Some(sn);
                        if let Some(r) = root {
                            self.list_add(Some(r), sn);
                        }
                        sn
                    }
                };
                if let Some(bytes) = fixed {
                    self.ast.str_mut(sn).s.extend_from_slice(bytes);
                } else if self.enc.is_utf8() {
                    self.ast.str_mut(sn).s.extend_from_slice(crate::unicode::fold(&s, &mut p));
                    continue;
                } else {
                    self.ast.str_mut(sn).s.extend_from_slice(&s[p..p + len]);
                }
            } else {
                alt_num = alt_num.saturating_mul(n + 1);
                if alt_num > THRESHOLD_CASE_FOLD_ALT_FOR_EXPANSION {
                    break;
                }
                if let Some(sn) = snode {
                    if !self.enc.is_utf8() {
                        self.update_string_node_case_fold(sn);
                    }
                    self.ast.str_mut(sn).flag |= NSTR_AMBIG;
                }
                if root.is_none() {
                    if let Some(pn) = prev_node {
                        let l = self.list_add(None, pn);
                        top_root = Some(l);
                        root = Some(l);
                    }
                }

                let (pn, varlen) = self.expand_case_fold_string_alt(items, &s, p, len)?;
                prev_node = Some(pn);
                if varlen {
                    match root {
                        None => top_root = Some(pn),
                        Some(r) => {
                            self.list_add(Some(r), pn);
                        }
                    }
                    root = Some(self.ast.car(pn));
                } else if let Some(r) = root {
                    self.list_add(Some(r), pn);
                }
                snode = None;
            }
            p += len;
        }
        if let Some(sn) = snode {
            if !self.enc.is_utf8() {
                self.update_string_node_case_fold(sn);
            }
            self.ast.str_mut(sn).flag |= NSTR_AMBIG;
        }

        if p < end {
            let srem = self.expand_case_fold_make_rem_string(&s[p..end]);
            if root.is_none() {
                if let Some(pn) = prev_node {
                    let l = self.list_add(None, pn);
                    top_root = Some(l);
                    root = Some(l);
                }
            }
            match root {
                None => prev_node = Some(srem),
                Some(r) => {
                    self.list_add(Some(r), srem);
                }
            }
        }

        /* ending */
        let top = top_root.or(prev_node).ok_or(ONIGERR_PARSER_BUG)?;
        self.ast.swap(node, top);
        self.ast.nodes[top] = Node::Freed;
        Ok(())
    }

    /// setup_tree does the following work.
    ///  1. check empty loop. (set qn->target_empty_info)
    ///  2. expand ignore-case in char class.
    ///  3. set memory status bit flags. (reg->mem_stats)
    ///  4. find invalid patterns in look-behind.
    ///  5. expand repeated string.
    fn setup_tree(&mut self, node: NodeId, state: i32) -> R<()> {
        self.check_limits()?;
        match self.ast.ntype(node) {
            NT_LIST => {
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    self.setup_tree(self.ast.car(cell), state)?;
                }
            }
            NT_ALT => {
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    self.setup_tree(self.ast.car(cell), state | IN_ALT)?;
                }
            }
            NT_STR => {
                if is_ignorecase(self.options) && !self.ast.str(node).is_raw() {
                    self.expand_case_fold_string(node, state)?;
                }
            }
            NT_BREF => {
                let br = self.ast.bref(node);
                let nest = br.state & NST_NEST_LEVEL != 0;
                for p in br.back.clone() {
                    if p > self.env.num_mem {
                        return Err(ONIGERR_INVALID_BACKREF);
                    }
                    bit_status_on_at(&mut self.env.backrefed_mem, p);
                    bit_status_on_at(&mut self.env.bt_mem_start, p);
                    if nest {
                        bit_status_on_at(&mut self.env.bt_mem_end, p);
                    }
                    let m = self.mem_node(p)?;
                    self.set_enclose_status(m, NST_MEM_BACKREFED);
                }
            }
            NT_QTFR => return self.setup_qtfr(node, state),
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                let t = en.target.ok_or(ONIGERR_PARSER_BUG)?;
                match en.typ {
                    ENCLOSE_OPTION => {
                        let options = self.options;
                        self.options = en.option;
                        let r = self.setup_tree(t, state);
                        self.options = options;
                        r?;
                    }
                    ENCLOSE_MEMORY => {
                        let mut state = state;
                        let (regnum, est) = (en.regnum, en.state);
                        if state & (IN_ALT | IN_NOT | IN_VAR_REPEAT | IN_CALL) != 0 {
                            bit_status_on_at(&mut self.env.bt_mem_start, regnum);
                        }
                        if est & NST_CALLED != 0 {
                            state |= IN_CALL;
                        }
                        if est & NST_RECURSION != 0 {
                            state |= IN_RECCALL;
                        } else if state & IN_RECCALL != 0 {
                            self.set_enclose_status(node, NST_RECURSION);
                        }
                        self.setup_tree(t, state)?;
                    }
                    ENCLOSE_STOP_BACKTRACK => self.setup_tree(t, state)?,
                    ENCLOSE_CONDITION => {
                        if en.state & NST_NAME_REF == 0
                            && self.env.num_named > 0
                            && SYNTAX_RUBY.bv(ONIG_SYN_CAPTURE_ONLY_NAMED_GROUP)
                            && self.env.option & ONIG_OPTION_CAPTURE_GROUP == 0
                        {
                            return Err(ONIGERR_NUMBERED_BACKREF_OR_CALL_NOT_ALLOWED);
                        }
                        if en.regnum > self.env.num_mem {
                            return Err(ONIGERR_INVALID_BACKREF);
                        }
                        self.setup_tree(t, state)?;
                    }
                    ENCLOSE_ABSENT => self.setup_tree(t, state)?,
                    _ => {}
                }
            }
            NT_ANCHOR => {
                let an = self.ast.anchor(node);
                match an.typ {
                    ANCHOR_PREC_READ => self.setup_tree(self.target(node)?, state)?,
                    ANCHOR_PREC_READ_NOT => self.setup_tree(self.target(node)?, state | IN_NOT)?,
                    ANCHOR_LOOK_BEHIND => {
                        let t = self.target(node)?;
                        let r = self.check_type_tree(t, ALLOWED_TYPE_IN_LB, ALLOWED_ENCLOSE_IN_LB, ALLOWED_ANCHOR_IN_LB)?;
                        if r > 0 {
                            return Err(ONIGERR_INVALID_LOOK_BEHIND_PATTERN);
                        }
                        self.setup_tree(t, state | IN_LOOK_BEHIND)?;
                        self.setup_look_behind(node)?;
                    }
                    ANCHOR_LOOK_BEHIND_NOT => {
                        let t = self.target(node)?;
                        let r = self.check_type_tree(
                            t,
                            ALLOWED_TYPE_IN_LB,
                            ALLOWED_ENCLOSE_IN_LB_NOT,
                            ALLOWED_ANCHOR_IN_LB_NOT,
                        )?;
                        if r > 0 {
                            return Err(ONIGERR_INVALID_LOOK_BEHIND_PATTERN);
                        }
                        self.setup_tree(t, state | IN_NOT | IN_LOOK_BEHIND)?;
                        self.setup_look_behind(node)?;
                    }
                    _ => {}
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn setup_qtfr(&mut self, node: NodeId, state: i32) -> R<()> {
        let mut state = state;
        let target = self.target(node)?;
        // Nonempty literal alternatives need neither empty-loop checks
        // nor capture bookkeeping. Case folding can change their shape.
        if !is_ignorecase(self.options) && self.ast.ntype(target) == NT_ALT {
            let mut branch = Some(target);
            while let Some(cell) = branch {
                let item = self.ast.car(cell);
                if self.ast.ntype(item) != NT_STR || self.ast.str(item).s.is_empty() {
                    break;
                }
                self.check_limits()?;
                branch = self.ast.cdr(cell);
            }
            if branch.is_none() {
                return Ok(());
            }
        }
        let qn = self.ast.qtfr(node);
        if is_repeat_infinite(qn.upper) || qn.upper >= 1 {
            let d = self.get_min_match_length(target)?;
            if d == 0 {
                self.ast.qtfr_mut(node).target_empty_info = NQ_TARGET_IS_EMPTY;
                let r = self.quantifiers_memory_node_info(target)?;
                if r > 0 {
                    self.ast.qtfr_mut(node).target_empty_info = r;
                }
            }
        }

        let qn = self.ast.qtfr(node);
        if qn.lower != qn.upper {
            state |= IN_VAR_REPEAT;
        }
        self.setup_tree(target, state)?;

        /* expand string */
        if self.ast.ntype(target) == NT_STR {
            let qn = self.ast.qtfr(node);
            if qn.lower > 1 {
                let n = qn.lower;
                let sn = self.ast.str(target).clone();
                let len = sn.s.len();
                let np = self.ast.new_str(&sn.s);
                self.ast.str_mut(np).flag = sn.flag;

                let mut i: i32 = 1;
                while i < n && (i as usize + 1) * len <= EXPAND_STRING_MAX_LENGTH {
                    self.ast.str_mut(np).s.extend_from_slice(&sn.s);
                    i += 1;
                }
                let qn = self.ast.qtfr(node);
                if i < qn.upper || is_repeat_infinite(qn.upper) {
                    let qn = self.ast.qtfr_mut(node);
                    qn.lower -= i;
                    if !is_repeat_infinite(qn.upper) {
                        qn.upper -= i;
                    }
                    let np1 = self.ast.new_list(np, None);
                    self.ast.swap(np1, node);
                    self.list_add(Some(node), np1);
                } else {
                    self.ast.swap(np, node);
                    self.ast.nodes[np] = Node::Freed;
                }
                return Ok(());
            }
        }
        Ok(())
    }

    /// Whether a lookbehind for `node` can take fewer characters than it goes
    /// back, as one can fold to what several do.
    pub(crate) fn falls_short(&mut self, node: Option<NodeId>) -> R<bool> {
        self.check_limits()?;
        let Some(node) = node else { return Ok(false) };
        Ok(match self.ast.ntype(node) {
            NT_STR => {
                let sn = self.ast.str(node);
                let (s, end) = (&sn.s, sn.s.len());
                let mut items = [CaseFoldCodeItem::default(); ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM];
                let mut p = 0;
                while sn.is_ambig() && p < end {
                    let len = self.enc.enclen(s, p, end);
                    let n = self.enc.get_case_fold_codes_by_str(self.case_fold_flag, s, p, end, &mut items);
                    if items.iter().take(usize::try_from(n).map_err(|_| n)?).any(|item| item.byte_len as usize > len) {
                        return Ok(true);
                    }
                    p += len;
                }
                false
            }
            NT_LIST | NT_ALT => {
                for cell in self.cells(node) {
                    if self.falls_short(Some(self.ast.car(cell)))? {
                        return Ok(true);
                    }
                }
                // What is called can have become longer than it was.
                self.ast.ntype(node) == NT_ALT && self.get_char_length_tree(node).is_err()
            }
            NT_QTFR | NT_CALL | NT_ENCLOSE => self.falls_short(self.ast.target(node))?,
            _ => false,
        })
    }

    pub(crate) fn look_behind_char_len(&mut self, node: NodeId) -> R<i32> {
        let an = self.ast.anchor(node);
        if an.char_len < 0 {
            let t = self.target(node)?;
            self.get_char_length_tree(t).map_err(|e| match e {
                CharLenError::Error(RB_REGEXP_STACK_OVERFLOW) => RB_REGEXP_STACK_OVERFLOW,
                _ => ONIGERR_INVALID_LOOK_BEHIND_PATTERN,
            })
        } else {
            Ok(an.char_len)
        }
    }

    // ---- where a match can be ----

    fn extent(&mut self, node: NodeId, options: u32) -> R<Extent> {
        self.check_limits()?;
        let any = Extent { starts: 0, ends: 0, nothing: false, min: 0, max: INF, late: INF };
        let length = |min, max| Extent { min, max, ..any };
        Ok(match self.ast.ntype(node) {
            NT_STR => {
                let sn = self.ast.str(node);
                let len = sn.s.len();
                if sn.is_dont_get_opt_info() {
                    // Case folded: a character of the subject can be longer.
                    length(case_fold_rem_string_min_len(self.enc, &sn.s), self.enc.max_len().saturating_mul(self.enc.strlen(&sn.s, 0, len)))
                } else {
                    Extent { nothing: len == 0, ..length(len, len) }
                }
            }
            NT_CCLASS if self.ast.cclass(node).mbuf.is_none() && !self.ast.cclass(node).is_not() => length(1, 1),
            NT_CTYPE | NT_CCLASS | NT_CANY => length(self.enc.min_len(), self.enc.max_len()),
            NT_ANCHOR => {
                let typ = self.ast.anchor(node).typ;
                Extent { starts: typ & (ANCHOR_BEGIN_BUF | ANCHOR_BEGIN_POSITION), ends: typ & ANCHOR_END_BUF_MASK, nothing: true, min: 0, max: 0, late: INF }
            }
            NT_LIST => {
                let mut all = Extent { nothing: true, max: 0, ..any };
                let mut list = Some(node);
                let mut first = true;
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    let item = self.extent(self.ast.car(cell), options)?;
                    if all.nothing {
                        all.starts |= if first { item.starts } else { item.starts & !ANCHOR_ANYCHAR_STAR_ML };
                    }
                    all.ends = if item.nothing { all.ends | item.ends } else { item.ends };
                    all.nothing &= item.nothing;
                    (all.min, all.max) = (distance_add(all.min, item.min), distance_add(all.max, item.max));
                    first = false;
                }
                all
            }
            NT_ALT => {
                let mut all = Extent { starts: !0, ends: !0, nothing: true, min: INF, max: 0, late: 0 };
                let mut list = Some(node);
                while let Some(cell) = list {
                    list = self.ast.cdr(cell);
                    let item = self.extent(self.ast.car(cell), options)?;
                    all = Extent {
                        starts: all.starts & item.starts, ends: all.ends & item.ends, nothing: all.nothing && item.nothing, min: all.min.min(item.min),
                        max: all.max.max(item.max), late: all.late.max(item.later()),
                    };
                }
                all
            }
            NT_QTFR => {
                let qn = self.ast.qtfr(node);
                let (lower, upper, greedy) = (qn.lower, qn.upper, qn.greedy);
                let target = self.target(node)?;
                if upper == 0 {
                    return Ok(Extent { nothing: true, ..length(0, 0) });
                }
                let each = self.extent(target, options)?;
                let max = if each.max == 0 { 0 } else if is_repeat_infinite(upper) { INF } else { distance_multiply(each.max, upper) };
                let length = length(distance_multiply(each.min, lower), max);
                if is_repeat_infinite(upper) && greedy && self.ast.ntype(target) == NT_CANY && is_multiline(options) {
                    Extent { starts: ANCHOR_ANYCHAR_STAR_ML, ..length }
                } else if lower > 0 {
                    Extent { min: length.min, max, late: INF, ..each }
                } else {
                    length
                }
            }
            NT_ENCLOSE => {
                let en = self.ast.enclose(node);
                let (typ, regnum) = (en.typ, en.regnum);
                if typ == ENCLOSE_ABSENT {
                    return Ok(any);
                }
                let options = if typ == ENCLOSE_OPTION { en.option } else { options };
                let mut all = self.extent(self.target(node)?, options)?;
                // What refers to a group depends on where it started, and a later place
                // can take the second branch of `(?>.*a|.*b)`.
                if typ == ENCLOSE_STOP_BACKTRACK || typ == ENCLOSE_MEMORY && bit_status_at(self.env.backrefed_mem, regnum) {
                    all.starts &= !ANCHOR_ANYCHAR_STAR_ML;
                }
                if typ == ENCLOSE_MEMORY {
                    let en = self.ast.enclose_mut(node);
                    (en.min_len, en.max_len) = (all.min, all.max);
                    en.state |= NST_MIN_FIXED | NST_MAX_FIXED;
                }
                all
            }
            _ => length(self.get_min_match_length(node)?, self.get_max_match_length(node)?),
        })
    }
}

/// What is known of each match of a part of the pattern.
#[derive(Clone, Copy)]
struct Extent {
    /// The anchors that it starts at, and `ANCHOR_ANYCHAR_STAR_ML` for one that
    /// starts with `.*` and can take a newline: that has to be tried at the first
    /// place of a search only.
    starts: i32,
    /// The anchors at the end of the string that it ends at.
    ends: i32,
    /// It takes nothing for sure.
    nothing: bool,
    /// How many bytes it takes.
    min: usize,
    max: usize,
    /// See `later`, for the branches of an alternation.
    late: usize,
}

impl Extent {
    /// How many bytes before the end of the string it can start at most, unless
    /// that is at the beginning of the string.
    fn later(&self) -> usize {
        if self.ends & ANCHOR_END_BUF_MASK != 0 {
            self.max
        } else if self.starts & ANCHOR_BEGIN_BUF != 0 {
            0
        } else {
            self.late
        }
    }
}

/// The cells of a list or an alternation. Most have a few, which are kept
/// inline rather than in a vector of their own.
struct Cells {
    inline: [NodeId; 8],
    len: usize,
    more: Vec<NodeId>,
}

impl Cells {
    fn push(&mut self, id: NodeId) {
        if self.more.is_empty() && self.len < self.inline.len() {
            self.inline[self.len] = id;
            self.len += 1;
        } else {
            if self.more.is_empty() {
                self.more.extend_from_slice(&self.inline[..self.len]);
            }
            self.more.push(id);
        }
    }
}

impl std::ops::Deref for Cells {
    type Target = [NodeId];

    fn deref(&self) -> &[NodeId] {
        if self.more.is_empty() { &self.inline[..self.len] } else { &self.more }
    }
}

impl<'a> IntoIterator for &'a Cells {
    type Item = &'a NodeId;
    type IntoIter = std::slice::Iter<'a, NodeId>;

    fn into_iter(self) -> Self::IntoIter {
        self.iter()
    }
}

impl IntoIterator for Cells {
    type Item = NodeId;
    type IntoIter = CellsIter;

    fn into_iter(self) -> CellsIter {
        CellsIter { cells: self, at: 0 }
    }
}

struct CellsIter {
    cells: Cells,
    at: usize,
}

impl Iterator for CellsIter {
    type Item = NodeId;

    fn next(&mut self) -> Option<NodeId> {
        let id = self.cells.get(self.at).copied();
        self.at += 1;
        id
    }
}

