//! Functions exported to C. Every symbol is named `rb_onigawara_*` because
//! the partial link of the Rust static library keeps only `rb_*` globals.
//!
//! No Ruby code runs while Rust frames are on the stack: warnings are
//! collected during compilation and handed back to C, which emits them after
//! the call returns. A raise from `Warning.warn` therefore never unwinds
//! through Rust.

#![allow(unsafe_code)]
// The contract of each export is documented in internal/onigawara.h.
#![allow(clippy::missing_safety_doc)]

use std::cell::RefCell;
use std::ffi::{c_char, c_int};
use std::panic::{self, AssertUnwindSafe};
use std::sync::Arc;

use crate::cache;
use crate::compile::{self, Regex};
use crate::enc::{self, Enc, OnigEncodingType};
use crate::error::*;
use crate::parser::{self, Warner};

/// Version of the interface between this crate and `re_engine.c`. The C side
/// refuses to use the engine when its own copy of the number differs.
pub const ABI_VERSION: u32 = 6;

#[unsafe(no_mangle)]
pub extern "C" fn rb_onigawara_abi_version() -> u32 {
    ABI_VERSION
}

thread_local! {
    static PANIC_MESSAGE: RefCell<Option<String>> = const { RefCell::new(None) };
}

/// Runs `f`, turning a panic into `on_panic` and remembering its message
/// for `rb_onigawara_take_panic_message`. Unwinding out of an
/// `extern "C"` function aborts the process, so every export goes through
/// here.
fn guard<T>(on_panic: T, f: impl FnOnce() -> T) -> T {
    match panic::catch_unwind(AssertUnwindSafe(f)) {
        Ok(v) => v,
        Err(payload) => {
            let msg = if let Some(s) = payload.downcast_ref::<&str>() {
                (*s).to_string()
            } else if let Some(s) = payload.downcast_ref::<String>() {
                s.clone()
            } else {
                "unknown panic".to_string()
            };
            PANIC_MESSAGE.with(|m| *m.borrow_mut() = Some(msg));
            on_panic
        }
    }
}

/// Copies the message of the last panic on this thread into `buf` as a
/// NUL-terminated string and clears it. Returns 0 when there was none.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_take_panic_message(buf: *mut c_char, len: usize) -> c_int {
    let msg = PANIC_MESSAGE.with(|m| m.borrow_mut().take());
    match msg {
        Some(msg) if len > 0 && !buf.is_null() => {
            let n = msg.len().min(len - 1);
            unsafe {
                std::ptr::copy_nonoverlapping(msg.as_ptr(), buf.cast(), n);
                *buf.add(n) = 0;
            }
            1
        }
        Some(_) => 1,
        None => 0,
    }
}

/// Registers `OnigEncodingASCII`, used to resolve the property names of
/// `\X` the same way regparse.c does, and the UTF-8 encoding, whose
/// character functions the engine does itself.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_init(ascii: *const OnigEncodingType, utf8: *const OnigEncodingType) {
    if !utf8.is_null() {
        enc::set_utf8(unsafe { Enc::from_ptr(utf8) });
    }
    if !ascii.is_null() {
        enc::set_ascii(unsafe { Enc::from_ptr(ascii) });
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn rb_onigawara_get_parse_depth_limit() -> u32 {
    parser::get_parse_depth_limit()
}

#[unsafe(no_mangle)]
pub extern "C" fn rb_onigawara_set_parse_depth_limit(depth: u32) -> c_int {
    parser::set_parse_depth_limit(depth);
    0
}

/// The engine's handle, `rb_onigawara_t` in C: what `Arc::into_raw` returns,
/// so that a pattern and its copies share one allocation.
pub type Handle = Regex;

pub const RB_REGEXP_WARN_ENABLED: c_int = 1;
pub const RB_REGEXP_WARN_VERBOSE: c_int = 2;

/// `struct rb_regexp_compile_result`
#[repr(C)]
pub struct CompileResult {
    pub code: c_int,
    /// `onig_errmsg_buffer`, NUL-terminated.
    pub message: [u8; ONIG_MAX_ERROR_MESSAGE_LEN],
    /// Warning messages, each terminated by NUL. Free with
    /// `rb_onigawara_free_bytes`.
    pub warnings: *mut u8,
    pub warnings_len: usize,
    /// Where the `%n` argument of the message lies in the pattern, for
    /// `OnigErrorInfo`; `has_par` is 0 when the message takes none.
    pub has_par: c_int,
    pub par_off: usize,
    pub par_len: usize,
}

struct CollectWarner {
    flags: c_int,
    out: Vec<u8>,
}

impl Warner for CollectWarner {
    fn enabled(&self) -> bool {
        self.flags & RB_REGEXP_WARN_ENABLED != 0
    }
    fn verbose(&self) -> bool {
        self.flags & RB_REGEXP_WARN_VERBOSE != 0
    }
    fn warn(&mut self, msg: &[u8]) {
        self.out.extend(msg.iter().copied().filter(|&b| b != 0));
        self.out.push(0);
    }
}

fn leak_bytes(v: Vec<u8>) -> (*mut u8, usize) {
    if v.is_empty() {
        return (std::ptr::null_mut(), 0);
    }
    let b = v.into_boxed_slice();
    let len = b.len();
    (Box::into_raw(b) as *mut u8, len)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_free_bytes(ptr: *mut u8, len: usize) {
    if !ptr.is_null() {
        drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)) });
    }
}

/// Returns the number of bytes copied before the NUL.
fn write_message(dst: &mut [u8; ONIG_MAX_ERROR_MESSAGE_LEN], msg: &[u8]) -> usize {
    let n = msg.len().min(dst.len() - 1);
    dst[..n].copy_from_slice(&msg[..n]);
    dst[n] = 0;
    n
}

/// Compiles `pat` with the Ruby syntax and the default case fold flag
/// (`onig_new` with `ONIG_SYNTAX_RUBY`). Returns 0 and sets `*out`, or
/// returns an error code and fills `res->message`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_compile(
    pat: *const u8,
    len: usize,
    options: u32,
    enc: *const OnigEncodingType,
    warn_flags: c_int,
    stack_limit: usize,
    out: *mut *mut Handle,
    res: *mut CompileResult,
) -> c_int {
    let source: &[u8] = if len == 0 { &[] } else { unsafe { std::slice::from_raw_parts(pat, len) } };
    let enc = unsafe { Enc::from_ptr(enc) };
    let res = unsafe { &mut *res };
    let out = unsafe { &mut *out };
    *out = std::ptr::null_mut();
    res.code = 0;
    res.message[0] = 0;
    res.warnings = std::ptr::null_mut();
    res.warnings_len = 0;
    res.has_par = 0;
    res.par_off = 0;
    res.par_len = 0;

    let mut warner = CollectWarner { flags: warn_flags, out: Vec::new() };
    let compiled = guard(Err(RB_REGEXP_PANICKED), || {
        let key = cache::Key { source, options, enc, flags: warn_flags };
        let compile = || {
            let regex = compile::compile(source, options, enc::ONIGENC_CASE_FOLD_MIN, enc, stack_limit, &mut warner)?;
            Ok((regex, warner.out.is_empty()))
        };
        cache::get_or_compile(key, compile).map_err(|e: compile::CompileError| {
            let msg = error_code_to_str(e.code, e.par.as_deref().map(|p| (enc, p)));
            write_message(&mut res.message, &msg);
            // The argument is always a piece of the pattern (a group or
            // property name), so any occurrence of it will do.
            if let Some(par) = e.par.as_deref() {
                let off = if par.is_empty() { Some(0) } else { source.windows(par.len()).position(|w| w == par) };
                if let Some(off) = off {
                    res.has_par = 1;
                    res.par_off = off;
                    res.par_len = par.len();
                }
            }
            e.code
        })
    });
    let code = match compiled {
        Ok(regex) => {
            *out = Arc::into_raw(regex).cast_mut();
            0
        }
        Err(code) => code,
    };
    let (w, wl) = leak_bytes(std::mem::take(&mut warner.out));
    res.warnings = w;
    res.warnings_len = wl;
    res.code = code;
    code
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_free(h: *mut Handle) {
    if !h.is_null() {
        // Dropping only frees memory, so this cannot panic in practice.
        drop(unsafe { Arc::from_raw(h) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_num_mem(h: *const Handle) -> c_int {
    let h = unsafe { &*h };
    h.num_mem
}

/// Formats an error code the way `onig_error_code_to_str` does, for codes
/// raised outside compilation (match errors).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_error_str(buf: *mut u8, code: c_int) -> c_int {
    let buf = unsafe { &mut *(buf as *mut [u8; ONIG_MAX_ERROR_MESSAGE_LEN]) };
    guard(RB_REGEXP_PANICKED, || write_message(buf, &error_code_to_str(code, None)) as c_int)
}

/// The number of named groups. With `rb_onigawara_name_at` this lets C
/// walk the names itself: a callback that builds Ruby objects could raise
/// and unwind through Rust.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_name_count(h: *const Handle) -> usize {
    let h = unsafe { &*h };
    h.names.as_ref().map_or(0, |table| table.len())
}

/// The `i`-th named group in definition order. Pointers stay valid while
/// the handle lives. Returns 0 when `i` is out of range.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_name_at(
    h: *const Handle,
    i: usize,
    name: *mut *const u8,
    name_len: *mut usize,
    ngroups: *mut c_int,
    groups: *mut *const c_int,
) -> c_int {
    let r: &Regex = unsafe { &*h };
    match r.names.as_ref().and_then(|table| table.entries().get(i)) {
        Some(e) => {
            unsafe {
                *name = e.name.as_ptr();
                *name_len = e.name.len();
                *ngroups = e.back_refs.len() as c_int;
                *groups = e.back_refs.as_ptr();
            }
            1
        }
        None => 0,
    }
}

/// Finds `name` among the named groups. Returns the number of groups and
/// points `*groups` at them (valid while the handle lives), or 0.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_name_find(
    h: *const Handle,
    name: *const u8,
    name_len: usize,
    groups: *mut *const c_int,
) -> c_int {
    let h = unsafe { &*h };
    let name: &[u8] = if name_len == 0 { &[] } else { unsafe { std::slice::from_raw_parts(name, name_len) } };
    match h.names.as_ref().and_then(|table| table.find(name)) {
        Some(e) => {
            unsafe { *groups = e.back_refs.as_ptr() };
            e.back_refs.len() as c_int
        }
        None => 0,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_copy(h: *const Handle) -> *mut Handle {
    unsafe { Arc::increment_strong_count(h) };
    h.cast_mut()
}

/// Memory owned by the handle, for ObjectSpace.memsize_of. A copy shares
/// the operations and counts them too.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_memsize(h: *const Handle) -> usize {
    let r = unsafe { &*h };
    // Arc puts its two counts before the pattern.
    2 * std::mem::size_of::<usize>() + r.memsize()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_linear_time_p(h: *const Handle) -> c_int {
    let h = unsafe { &*h };
    guard(0, || crate::linear::is_linear(h) as c_int)
}

/// Called every 128 steps; returns 0, ONIGERR_TIMEOUT or
/// RB_REGEXP_INTERRUPTED. It must not longjmp.
pub type CheckFunc = unsafe extern "C" fn(data: *mut std::ffi::c_void) -> c_int;

unsafe fn subject<'a>(str: *const u8, len: usize) -> &'a [u8] {
    if len == 0 { &[] } else { unsafe { std::slice::from_raw_parts(str, len) } }
}

unsafe fn region<'a>(beg: *mut isize, end: *mut isize, num_regs: c_int) -> Option<crate::exec::Region<'a>> {
    let n = usize::try_from(num_regs).ok().filter(|&n| n > 0)?;
    if beg.is_null() || end.is_null() {
        return None;
    }
    Some(crate::exec::Region {
        beg: unsafe { std::slice::from_raw_parts_mut(beg, n) },
        end: unsafe { std::slice::from_raw_parts_mut(end, n) },
    })
}

/// `onig_search_gpos`. Positions are offsets into `str`; `beg`/`end` hold at
/// least `num_mem + 1` registers or are NULL.
/// A non-null size points to the requested cache length. If supplied,
/// bits is exclusively borrowed for that many bytes for this call only.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rb_onigawara_search(
    h: *const Handle,
    str: *const u8,
    len: usize,
    gpos: isize,
    start: isize,
    range: isize,
    beg: *mut isize,
    end: *mut isize,
    num_regs: c_int,
    option: u32,
    check: Option<CheckFunc>,
    data: *mut std::ffi::c_void,
    bits: *mut u8,
    size: *mut usize,
) -> isize {
    let h = unsafe { &*h };
    let size = unsafe { size.as_mut() };
    let bits = size.as_deref().filter(|_| !bits.is_null())
        .map(|&len| unsafe { std::slice::from_raw_parts_mut(bits, len) });
    let sb = unsafe { subject(str, len) };
    let region = unsafe { region(beg, end, num_regs) };
    if region.as_ref().is_some_and(|r| r.beg.len() < h.num_mem as usize + 1) {
        return ONIGERR_INVALID_ARGUMENT as isize;
    }
    let mut checker = move || match check {
        Some(f) => unsafe { f(data) },
        None => 0,
    };
    guard(RB_REGEXP_PANICKED as isize, move || {
        crate::exec::search(h, sb, gpos, start, range, region, option, &mut checker, bits, size)
    })
}

/// A bounded search from `start` on without callbacks.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_try(
    h: *const Handle,
    str: *const u8,
    len: usize,
    start: usize,
    beg: *mut isize,
    end: *mut isize,
    num_regs: c_int,
) -> isize {
    let h = unsafe { &*h };
    let sb = unsafe { subject(str, len) };
    let region = unsafe { region(beg, end, num_regs) };
    if region.as_ref().is_some_and(|r| r.beg.len() < h.num_mem as usize + 1) {
        return ONIGERR_INVALID_ARGUMENT as isize;
    }
    if crate::exec::lacks(h, sb, start) {
        return ONIG_MISMATCH as isize;
    }
    guard(RB_REGEXP_PANICKED as isize, move || {
        crate::exec::short_search(h, sb, start, region).unwrap_or_else(|at| RB_REGEXP_GO_ON - at as isize)
    })
}

/// The same for a match at `at` only. Returns its length.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rb_onigawara_try_match(
    h: *const Handle,
    str: *const u8,
    len: usize,
    at: usize,
    beg: *mut isize,
    end: *mut isize,
    num_regs: c_int,
    valid: c_int,
) -> isize {
    let h = unsafe { &*h };
    let sb = unsafe { subject(str, len) };
    let region = unsafe { region(beg, end, num_regs) };
    if at > len || region.as_ref().is_some_and(|r| r.beg.len() < h.num_mem as usize + 1) {
        return RB_REGEXP_GO_ON;
    }
    if crate::exec::misses(h, sb, at) {
        return ONIG_MISMATCH as isize;
    }
    guard(RB_REGEXP_PANICKED as isize, move || {
        crate::exec::short_match(h, sb, valid != 0, at, region).unwrap_or(RB_REGEXP_GO_ON)
    })
}

/// Puts one match after another into the register slices.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rb_onigawara_batch(
    h: *const Handle,
    str: *const u8,
    len: usize,
    start: usize,
    beg: *mut isize,
    end: *mut isize,
    num_regs: c_int,
    empty: c_int,
) -> isize {
    let h = unsafe { &*h };
    let sb = unsafe { subject(str, len) };
    let Some(out) = (unsafe { region(beg, end, num_regs) }) else { return -1 };
    guard(RB_REGEXP_PANICKED as isize, move || crate::exec::batch(h, sb, start, out, empty != 0))
}

/// `onig_match`: returns the length of the match at `at`.
#[unsafe(no_mangle)]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rb_onigawara_match(
    h: *const Handle,
    str: *const u8,
    len: usize,
    at: isize,
    beg: *mut isize,
    end: *mut isize,
    num_regs: c_int,
    option: u32,
    check: Option<CheckFunc>,
    data: *mut std::ffi::c_void,
) -> isize {
    let h = unsafe { &*h };
    let sb = unsafe { subject(str, len) };
    let region = unsafe { region(beg, end, num_regs) };
    if region.as_ref().is_some_and(|r| r.beg.len() < h.num_mem as usize + 1) {
        return ONIGERR_INVALID_ARGUMENT as isize;
    }
    if !usize::try_from(at).is_ok_and(|at| at <= len) {
        return ONIG_MISMATCH as isize;
    }
    let mut checker = move || match check {
        Some(f) => unsafe { f(data) },
        None => 0,
    };
    guard(RB_REGEXP_PANICKED as isize, move || {
        crate::exec::match_at_pos(h, sb, at, region, option, &mut checker)
    })
}

/// Fields of the compiled pattern that live in `regex_t` on the C side.
#[repr(C)]
pub struct Header {
    pub options: u32,
    pub num_mem: c_int,
    pub case_fold_flag: u32,
    pub trailing_comment: c_int,
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn rb_onigawara_header(h: *const Handle, out: *mut Header) {
    let h = unsafe { &*h };
    unsafe {
        *out = Header {
            options: h.options,
            num_mem: h.num_mem,
            case_fold_flag: h.case_fold_flag,
            trailing_comment: h.trailing_comment.into(),
        };
    }
}
