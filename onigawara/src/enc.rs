//! Encoding operations on slices and offsets. UTF-8, US-ASCII and ASCII-8BIT
//! use Rust after registration. Other encodings use Ruby's OnigEncodingType
//! callbacks from include/ruby/onigmo.h.

#![allow(unsafe_code)]

use crate::{unicode, utf8};
use std::cmp::Ordering;
use std::ffi::{c_char, c_int, c_uint, c_void};
use std::panic::{self, AssertUnwindSafe};

pub type CodePoint = u32;

pub const ONIGENC_CODE_TO_MBC_MAXLEN: usize = 7;
pub const ONIGENC_MBC_CASE_FOLD_MAXLEN: usize = 18;
pub const ONIGENC_MAX_COMP_CASE_FOLD_CODE_LEN: usize = 3;
pub const ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM: usize = 13;

pub const ONIGENC_FLAG_UNICODE: c_uint = 1;
/* see regexec.c: ENC_DUMMY_FLAG mirrors encoding.c */
const ENC_DUMMY_FLAG: c_int = 1 << 24;

pub const CTYPE_NEWLINE: u32 = 0;
pub const CTYPE_ALPHA: u32 = 1;
pub const CTYPE_BLANK: u32 = 2;
pub const CTYPE_CNTRL: u32 = 3;
pub const CTYPE_DIGIT: u32 = 4;
pub const CTYPE_GRAPH: u32 = 5;
pub const CTYPE_LOWER: u32 = 6;
pub const CTYPE_PRINT: u32 = 7;
pub const CTYPE_PUNCT: u32 = 8;
pub const CTYPE_SPACE: u32 = 9;
pub const CTYPE_UPPER: u32 = 10;
pub const CTYPE_XDIGIT: u32 = 11;
pub const CTYPE_WORD: u32 = 12;
pub const CTYPE_ALNUM: u32 = 13;
pub const CTYPE_ASCII: u32 = 14;

pub const INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR: u32 = 1 << 30;
pub const ONIGENC_CASE_FOLD_MIN: u32 = INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR;

#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct CaseFoldCodeItem {
    pub byte_len: c_int,
    pub code_len: c_int,
    pub code: [CodePoint; ONIGENC_MAX_COMP_CASE_FOLD_CODE_LEN],
}

pub type ApplyAllCaseFoldFunc =
    unsafe extern "C" fn(from: CodePoint, to: *mut CodePoint, to_len: c_int, arg: *mut c_void) -> c_int;

/// Layout of `struct OnigEncodingTypeST`.
#[repr(C)]
pub struct OnigEncodingType {
    pub precise_mbc_enc_len: Option<unsafe extern "C" fn(*const u8, *const u8, *const OnigEncodingType) -> c_int>,
    pub name: *const c_char,
    pub max_enc_len: c_int,
    pub min_enc_len: c_int,
    pub is_mbc_newline: Option<unsafe extern "C" fn(*const u8, *const u8, *const OnigEncodingType) -> c_int>,
    pub mbc_to_code: Option<unsafe extern "C" fn(*const u8, *const u8, *const OnigEncodingType) -> CodePoint>,
    pub code_to_mbclen: Option<unsafe extern "C" fn(CodePoint, *const OnigEncodingType) -> c_int>,
    pub code_to_mbc: Option<unsafe extern "C" fn(CodePoint, *mut u8, *const OnigEncodingType) -> c_int>,
    pub mbc_case_fold:
        Option<unsafe extern "C" fn(c_uint, *mut *const u8, *const u8, *mut u8, *const OnigEncodingType) -> c_int>,
    pub apply_all_case_fold:
        Option<unsafe extern "C" fn(c_uint, ApplyAllCaseFoldFunc, *mut c_void, *const OnigEncodingType) -> c_int>,
    pub get_case_fold_codes_by_str: Option<
        unsafe extern "C" fn(c_uint, *const u8, *const u8, *mut CaseFoldCodeItem, *const OnigEncodingType) -> c_int,
    >,
    pub property_name_to_ctype: Option<unsafe extern "C" fn(*const OnigEncodingType, *const u8, *const u8) -> c_int>,
    pub is_code_ctype: Option<unsafe extern "C" fn(CodePoint, c_uint, *const OnigEncodingType) -> c_int>,
    pub get_ctype_code_range:
        Option<unsafe extern "C" fn(c_uint, *mut CodePoint, *mut *const CodePoint, *const OnigEncodingType) -> c_int>,
    pub left_adjust_char_head:
        Option<unsafe extern "C" fn(*const u8, *const u8, *const u8, *const OnigEncodingType) -> *mut u8>,
    pub is_allowed_reverse_match: Option<unsafe extern "C" fn(*const u8, *const u8, *const OnigEncodingType) -> c_int>,
    pub case_map: *const c_void,
    pub ruby_encoding_index: c_int,
    pub flags: c_uint,
}

// The tables are immutable C statics shared by every thread.
unsafe impl Sync for OnigEncodingType {}

/// An encoding of the C layer. Encodings are static in Ruby and never freed.
#[derive(Clone, Copy)]
pub struct Enc {
    t: &'static OnigEncodingType,
    /// Bytes below 0x80 are one-byte characters with that code
    /// (`rb_enc_asciicompat`), so the C layer need not be asked about them.
    ascii: bool,
    kind: Kind,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    Binary,
    UsAscii,
    Utf8,
    Other,
}

impl PartialEq for Enc {
    fn eq(&self, other: &Self) -> bool {
        std::ptr::eq(self.t, other.t)
    }
}
impl Eq for Enc {}

impl std::fmt::Debug for Enc {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "Enc({:p})", self.t)
    }
}

static ASCII: std::sync::OnceLock<Enc> = std::sync::OnceLock::new();

/// Sets the ASCII encoding (`OnigEncodingASCII`), needed to look up the
/// property names used by `\X` the same way regparse.c does.
pub fn set_ascii(enc: Enc) {
    let _ = ASCII.set(enc);
}

fn ascii() -> Enc {
    *ASCII.get().expect("ASCII encoding is not registered")
}

static UTF8: std::sync::OnceLock<&'static OnigEncodingType> = std::sync::OnceLock::new();

pub fn set_utf8(enc: Enc) {
    let _ = UTF8.set(enc.t);
}

fn has_utf8_functions(t: &OnigEncodingType) -> bool {
    let Some(u) = UTF8.get() else {
        return false;
    };
    if std::ptr::eq(t, *u) {
        return true;
    }
    let f = |t: &OnigEncodingType| {
        [
            t.precise_mbc_enc_len.map(|f| f as usize),
            t.mbc_to_code.map(|f| f as usize),
            t.is_mbc_newline.map(|f| f as usize),
            t.mbc_case_fold.map(|f| f as usize),
            t.apply_all_case_fold.map(|f| f as usize),
            t.get_case_fold_codes_by_str.map(|f| f as usize),
            t.code_to_mbclen.map(|f| f as usize),
            t.code_to_mbc.map(|f| f as usize),
            t.property_name_to_ctype.map(|f| f as usize),
            t.is_code_ctype.map(|f| f as usize),
            t.get_ctype_code_range.map(|f| f as usize),
            t.is_allowed_reverse_match.map(|f| f as usize),
            t.left_adjust_char_head.map(|f| f as usize),
        ]
    };
    f(t) == f(u)
}

/// An empty Rust slice has a dangling pointer, which the functions of the
/// encoding tables must not be given, so it is replaced with this buffer.
static EMPTY: [u8; 8] = [0; 8];

#[inline]
fn range(s: &[u8], p: usize, end: usize) -> (*const u8, *const u8) {
    assert!(p <= end && end <= s.len(), "position out of range");
    let base = if s.is_empty() { EMPTY.as_ptr() } else { s.as_ptr() };
    // In bounds by the assertion above.
    unsafe { (base.add(p), base.add(end)) }
}

#[cold]
fn copy_rest(s: &[u8], p: &mut usize, end: usize, out: &mut [u8]) -> usize {
    let rest = end - *p;
    out[..rest].copy_from_slice(&s[*p..end]);
    *p = end;
    rest
}

/// A result of `precise_mbc_enc_len`, decoded from the `ONIGENC_MBCLEN_*`
/// encoding of onigmo.h.
pub enum MbcLen {
    /// A whole character of this many bytes.
    CharFound(usize),
    /// A character cut short by `end`, missing this many bytes.
    NeedMore(usize),
    Invalid,
}

impl Enc {
    /// # Safety
    /// `t` must point to an encoding table that lives for the whole process.
    pub unsafe fn from_ptr(t: *const OnigEncodingType) -> Enc {
        let t = unsafe { &*t };
        let ascii = t.min_enc_len == 1 && (t.ruby_encoding_index & ENC_DUMMY_FLAG) == 0;
        // The first three entries of ruby_preserved_encindex in encindex.h.
        let kind = match (t.ruby_encoding_index, t.max_enc_len) {
            (0, 1) => Kind::Binary,
            (2, 1) => Kind::UsAscii,
            (_, 4) if ascii && has_utf8_functions(t) => Kind::Utf8,
            _ => Kind::Other,
        };
        Enc { t, ascii, kind }
    }

    pub fn as_ptr(self) -> *const OnigEncodingType {
        self.t
    }

    #[inline]
    pub fn min_len(self) -> usize {
        self.t.min_enc_len as usize
    }

    #[inline]
    pub fn max_len(self) -> usize {
        self.t.max_enc_len as usize
    }

    #[inline]
    pub fn is_single_byte(self) -> bool {
        self.t.max_enc_len == 1
    }

    #[inline]
    pub fn is_unicode(self) -> bool {
        (self.t.flags & ONIGENC_FLAG_UNICODE) != 0
    }

    /// Whether every byte that can start a character starts one wherever it
    /// occurs, so that scanning bytes finds only character heads: the
    /// single-byte encodings, UTF-8 and CESU-8.
    #[inline]
    pub fn is_self_synchronizing(self) -> bool {
        self.is_single_byte() || (self.is_unicode() && self.t.min_enc_len == 1)
    }

    #[inline]
    pub fn is_dummy(self) -> bool {
        (self.t.ruby_encoding_index & ENC_DUMMY_FLAG) != 0
    }

    /// `ONIGENC_PRECISE_MBC_ENC_LEN`.
    pub fn precise_mbc_enc_len(self, s: &[u8], p: usize, end: usize) -> i32 {
        if self.ascii_only() {
            return if self.kind == Kind::UsAscii && p < end && !s[p].is_ascii() { -1 } else { 1 };
        }
        if self.is_utf8() {
            return if p < end { utf8::precise_len(s, p, end) } else { -2 };
        }
        let (pp, pe) = range(s, p, end);
        unsafe { (self.t.precise_mbc_enc_len.expect("precise_mbc_enc_len"))(pp, pe, self.t) }
    }

    #[cold]
    fn is_cut_short(self, s: &[u8], p: usize, end: usize) -> bool {
        matches!(self.mbclen(s, p, end), MbcLen::NeedMore(_))
    }

    #[inline]
    pub fn mbclen(self, s: &[u8], p: usize, end: usize) -> MbcLen {
        match self.precise_mbc_enc_len(s, p, end) {
            n @ 1.. => MbcLen::CharFound(n as usize),
            n @ ..=-2 => MbcLen::NeedMore((-1 - n) as usize),
            _ => MbcLen::Invalid,
        }
    }

    /// `onigenc_mbclen`: the length of the character at `p`, never beyond `end`.
    #[inline]
    pub fn mbc_enc_len(self, s: &[u8], p: usize, end: usize) -> usize {
        if p >= end {
            return 0;
        }
        if self.ascii && s[p] < 0x80 {
            return 1;
        }
        self.mbc_enc_len_multibyte(s, p, end)
    }

    fn mbc_enc_len_multibyte(self, s: &[u8], p: usize, end: usize) -> usize {
        match self.mbclen(s, p, end) {
            MbcLen::CharFound(n) => n.min(end - p),
            MbcLen::NeedMore(_) => end - p,
            MbcLen::Invalid => 1,
        }
    }

    /// The `enclen()` macro of regenc.h: the length of the character at `p`,
    /// never beyond `end`.
    #[inline]
    pub fn enclen(self, s: &[u8], p: usize, end: usize) -> usize {
        if self.t.max_enc_len == self.t.min_enc_len {
            if p < end { (self.t.min_enc_len as usize).min(end - p) } else { 0 }
        } else {
            self.mbc_enc_len(s, p, end)
        }
    }

    /// `enclen_approx` of regexec.c: like `enclen`, but a character cut
    /// short by `end` reports its full length, so callers can see that it
    /// does not fit.
    #[inline]
    pub fn enclen_approx(self, s: &[u8], p: usize, end: usize) -> usize {
        if p >= end {
            0
        } else if self.t.max_enc_len == self.t.min_enc_len {
            self.min_len()
        } else if self.ascii && s[p] < 0x80 {
            1
        } else {
            match self.mbclen(s, p, end) {
                MbcLen::CharFound(n) => n,
                MbcLen::NeedMore(n) => end - p + n,
                MbcLen::Invalid => 1,
            }
        }
    }

    /// `rb_enc_asciicompat` as regexec.c defines it.
    #[inline]
    pub fn is_ascii_compatible(self) -> bool {
        self.t.min_enc_len == 1 && (self.t.ruby_encoding_index & ENC_DUMMY_FLAG) == 0
    }

    /// `ONIGENC_IS_MBC_ASCII_WORD` as regexec.c redefines it for Ruby.
    #[inline]
    pub fn is_mbc_ascii_word(self, s: &[u8], p: usize, end: usize) -> bool {
        if self.is_ascii_compatible() {
            p < end && (s[p].is_ascii_alphanumeric() || s[p] == b'_')
        } else {
            Enc::ascii_is_code_ctype(self.mbc_to_code(s, p, end), CTYPE_WORD)
        }
    }

    #[inline]
    pub(crate) fn is_utf8(self) -> bool {
        self.kind == Kind::Utf8
    }

    /// Whether `other` is the same encoding.
    pub(crate) fn is(self, other: Enc) -> bool {
        std::ptr::eq(self.t, other.t)
    }

    #[inline]
    pub(crate) fn ascii_only(self) -> bool {
        matches!(self.kind, Kind::Binary | Kind::UsAscii)
    }

    /// `ONIGENC_MBC_TO_CODE`. Returns 0 at the end of the buffer.
    pub fn mbc_to_code(self, s: &[u8], p: usize, end: usize) -> CodePoint {
        if p >= end {
            return 0;
        }
        if self.ascii_only() || (self.ascii && s[p] < 0x80) {
            return s[p] as CodePoint;
        }
        if self.is_utf8() {
            return crate::utf8::to_code(s, p, end);
        }
        let (pp, pe) = range(s, p, end);
        unsafe { (self.t.mbc_to_code.expect("mbc_to_code"))(pp, pe, self.t) }
    }

    pub fn is_mbc_newline(self, s: &[u8], p: usize, end: usize) -> bool {
        if p >= end {
            return false;
        }
        if self.ascii_only() || (self.ascii && s[p] < 0x80) {
            return s[p] == 0x0a;
        }
        if self.is_utf8() {
            // Ruby builds without USE_UNICODE_ALL_LINE_TERMINATORS.
            return false;
        }
        let (pp, pe) = range(s, p, end);
        unsafe { (self.t.is_mbc_newline.expect("is_mbc_newline"))(pp, pe, self.t) != 0 }
    }

    pub fn code_to_mbclen(self, code: CodePoint) -> i32 {
        if self.is_utf8() {
            return utf8::encoded_len(code);
        }
        if self.ascii_only() {
            return if code <= 255 { 1 } else { crate::error::ONIGERR_INVALID_CODE_POINT_VALUE };
        }
        unsafe { (self.t.code_to_mbclen.expect("code_to_mbclen"))(code, self.t) }
    }

    /// Writes the bytes of `code` to `buf`. Returns the length or an error code.
    pub fn code_to_mbc(self, code: CodePoint, buf: &mut [u8; ONIGENC_CODE_TO_MBC_MAXLEN]) -> i32 {
        if self.is_utf8() {
            return utf8::encode(code, buf);
        }
        if self.ascii_only() {
            let Ok(byte) = u8::try_from(code) else { return crate::error::ONIGERR_INVALID_CODE_POINT_VALUE };
            buf[0] = byte;
            return 1;
        }
        let n = unsafe { (self.t.code_to_mbc.expect("code_to_mbc"))(code, buf.as_mut_ptr(), self.t) };
        assert!(n <= ONIGENC_CODE_TO_MBC_MAXLEN as i32, "code_to_mbc overflow");
        n
    }

    /// `ONIGENC_MBC_CASE_FOLD`: folds the character at `*p` into `out`,
    /// advances `*p` and returns the number of bytes written.
    #[inline]
    pub fn mbc_case_fold(
        self,
        flag: u32,
        s: &[u8],
        p: &mut usize,
        end: usize,
        out: &mut [u8; ONIGENC_MBC_CASE_FOLD_MAXLEN],
    ) -> usize {
        if *p >= end {
            return 0;
        }
        if self.ascii_only() || (self.ascii && s[*p] < 0x80) {
            // ASCII folds to lower case in every encoding Ruby has.
            out[0] = s[*p].to_ascii_lowercase();
            *p += 1;
            return 1;
        }
        if self.is_utf8() {
            let bytes = unicode::fold(&s[..end], p);
            out[..bytes.len()].copy_from_slice(bytes);
            return bytes.len();
        }
        if end - *p < ONIGENC_CODE_TO_MBC_MAXLEN && self.is_cut_short(s, *p, end) {
            return copy_rest(s, p, end, out);
        }
        let (pp, pe) = range(s, *p, end);
        let mut cur = pp;
        let n = unsafe { (self.t.mbc_case_fold.expect("mbc_case_fold"))(flag, &mut cur, pe, out.as_mut_ptr(), self.t) };
        let adv = cur.addr().checked_sub(pp.addr()).unwrap_or(usize::MAX);
        assert!(0 < adv && adv <= end - *p, "mbc_case_fold moved out of range");
        let n = usize::try_from(n).unwrap_or(usize::MAX);
        assert!(n <= ONIGENC_MBC_CASE_FOLD_MAXLEN, "mbc_case_fold overflow");
        *p += adv;
        n
    }

    /// `ONIGENC_APPLY_ALL_CASE_FOLD`. `f` returns 0 to continue.
    pub fn apply_all_case_fold(self, flag: u32, f: &mut dyn FnMut(CodePoint, &[CodePoint]) -> i32) -> i32 {
        if self.is_utf8() {
            return unicode::apply_all(flag, f);
        }
        if self.ascii_only() {
            for c in b'A'..=b'Z' {
                let (lower, upper) = (c.to_ascii_lowercase() as u32, c as u32);
                let r = f(upper, &[lower]);
                if r != 0 { return r; }
                let r = f(lower, &[upper]);
                if r != 0 { return r; }
            }
            return 0;
        }
        struct Ctx<'a> {
            f: &'a mut dyn FnMut(CodePoint, &[CodePoint]) -> i32,
            panic: Option<Box<dyn std::any::Any + Send>>,
        }
        unsafe extern "C" fn tramp(from: CodePoint, to: *mut CodePoint, to_len: c_int, arg: *mut c_void) -> c_int {
            let ctx = unsafe { &mut *(arg as *mut Ctx) };
            let to = unsafe { std::slice::from_raw_parts(to, usize::try_from(to_len).unwrap_or(0)) };
            match panic::catch_unwind(AssertUnwindSafe(|| (ctx.f)(from, to))) {
                Ok(r) => r,
                Err(payload) => {
                    ctx.panic = Some(payload);
                    crate::error::ONIGERR_PARSER_BUG
                }
            }
        }
        let mut ctx = Ctx { f, panic: None };
        let r = unsafe {
            (self.t.apply_all_case_fold.expect("apply_all_case_fold"))(
                flag,
                tramp,
                &mut ctx as *mut Ctx as *mut c_void,
                self.t,
            )
        };
        if let Some(payload) = ctx.panic.take() {
            panic::resume_unwind(payload);
        }
        r
    }

    /// `ONIGENC_GET_CASE_FOLD_CODES_BY_STR`.
    pub fn get_case_fold_codes_by_str(
        self,
        flag: u32,
        s: &[u8],
        p: usize,
        end: usize,
        items: &mut [CaseFoldCodeItem; ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM],
    ) -> i32 {
        if p >= end {
            return 0;
        }
        if self.is_utf8() {
            return unicode::alternatives(&s[p..end], flag, items);
        }
        if self.ascii_only() {
            if !s[p].is_ascii_alphabetic() {
                return 0;
            }
            items[0] = CaseFoldCodeItem { byte_len: 1, code_len: 1, code: [(s[p] ^ 32) as u32, 0, 0] };
            return 1;
        }
        let (pp, pe) = range(s, p, end);
        let n = unsafe {
            (self.t.get_case_fold_codes_by_str.expect("get_case_fold_codes_by_str"))(
                flag,
                pp,
                pe,
                items.as_mut_ptr(),
                self.t,
            )
        };
        assert!(n <= ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM as i32, "too many case fold codes");
        n
    }

    pub fn property_name_to_ctype(self, name: &[u8]) -> i32 {
        if self.ascii_only() {
            const NAMES: [&[u8]; 14] = [
                b"alpha", b"blank", b"cntrl", b"digit", b"graph", b"lower", b"print",
                b"punct", b"space", b"upper", b"xdigit", b"word", b"alnum", b"ascii",
            ];
            return NAMES.iter().position(|n| n.eq_ignore_ascii_case(name))
                .map_or(crate::error::ONIGERR_INVALID_CHAR_PROPERTY_NAME, |i| i as i32 + 1);
        }
        if self.is_utf8() {
            return unicode::property(name);
        }
        let (pp, pe) = range(name, 0, name.len());
        unsafe { (self.t.property_name_to_ctype.expect("property_name_to_ctype"))(self.t, pp, pe) }
    }

    /// `env->enc->property_name_to_ctype(ONIG_ENCODING_ASCII, ...)`, used for
    /// the ASCII property names built into the parser.
    pub fn property_name_to_ctype_ascii(self, name: &[u8]) -> i32 {
        if self.kind != Kind::Other {
            return self.property_name_to_ctype(name);
        }
        let (pp, pe) = range(name, 0, name.len());
        unsafe { (self.t.property_name_to_ctype.expect("property_name_to_ctype"))(ascii().t, pp, pe) }
    }

    #[inline]
    pub fn is_code_ctype(self, code: CodePoint, ctype: u32) -> bool {
        if self.is_utf8() {
            return unicode::is_ctype(code, ctype);
        }
        if self.ascii_only() {
            return ctype <= CTYPE_ASCII && Self::ascii_is_code_ctype(code, ctype);
        }
        unsafe { (self.t.is_code_ctype.expect("is_code_ctype"))(code, ctype, self.t) != 0 }
    }

    /// `ONIGENC_GET_CTYPE_CODE_RANGE`. On success returns `sb_out` and the
    /// static range table `[n, from1, to1, ...]`.
    pub fn get_ctype_code_range(self, ctype: u32) -> Result<(CodePoint, &'static [CodePoint]), i32> {
        if self.is_utf8() {
            return Ok((0x80, unicode::ranges(ctype)?));
        }
        if self.ascii_only() {
            return Err(crate::error::ONIG_NO_SUPPORT_CONFIG);
        }
        let mut sb_out: CodePoint = 0;
        let mut ranges: *const CodePoint = std::ptr::null();
        let r = unsafe {
            (self.t.get_ctype_code_range.expect("get_ctype_code_range"))(ctype, &mut sb_out, &mut ranges, self.t)
        };
        if r != 0 {
            return Err(r);
        }
        assert!(!ranges.is_null(), "get_ctype_code_range returned no table");
        // The tables in enc/ are static arrays of 1 + 2n code points.
        let n = unsafe { *ranges } as usize;
        Ok((sb_out, unsafe { std::slice::from_raw_parts(ranges, 1 + 2 * n) }))
    }

    /// `ONIGENC_LEFT_ADJUST_CHAR_HEAD`: the head of the character containing `p`.
    #[inline]
    pub fn left_adjust_char_head(self, s: &[u8], start: usize, p: usize, end: usize) -> usize {
        assert!(start <= p && p <= end && end <= s.len(), "position out of range");
        // No character starts at `end`, so it stays as is.
        if p == start || p == end || self.is_single_byte() {
            return p;
        }
        if self.is_utf8() {
            return crate::utf8::left_adjust_char_head(s, start, p);
        }
        self.left_adjust_char_head_c(s, start, p, end)
    }

    fn left_adjust_char_head_c(self, s: &[u8], start: usize, p: usize, end: usize) -> usize {
        let base = s.as_ptr();
        let r = unsafe {
            (self.t.left_adjust_char_head.expect("left_adjust_char_head"))(base.add(start), base.add(p), base.add(end), self.t)
        };
        r.addr()
            .checked_sub(base.addr())
            .filter(|off| (start..=p).contains(off))
            .expect("left_adjust_char_head out of range")
    }

    pub fn is_allowed_reverse_match(self, s: &[u8], p: usize, end: usize) -> bool {
        if self.kind != Kind::Other {
            return true;
        }
        let (pp, pe) = range(s, p, end);
        unsafe { (self.t.is_allowed_reverse_match.expect("is_allowed_reverse_match"))(pp, pe, self.t) != 0 }
    }

    // Shorthands of regenc.h

    #[inline]
    pub fn is_code_word(self, code: CodePoint) -> bool {
        self.is_code_ctype(code, CTYPE_WORD)
    }

    #[inline]
    pub fn is_code_digit(self, code: CodePoint) -> bool {
        self.is_code_ctype(code, CTYPE_DIGIT)
    }

    #[inline]
    pub fn is_code_xdigit(self, code: CodePoint) -> bool {
        self.is_code_ctype(code, CTYPE_XDIGIT)
    }

    #[inline]
    pub fn is_code_upper(self, code: CodePoint) -> bool {
        self.is_code_ctype(code, CTYPE_UPPER)
    }

    #[inline]
    pub fn is_code_newline(self, code: CodePoint) -> bool {
        self.is_code_ctype(code, CTYPE_NEWLINE)
    }

    #[inline]
    pub fn is_mbc_head(self, s: &[u8], p: usize, end: usize) -> bool {
        self.mbc_enc_len(s, p, end) != 1
    }

    /// `ONIGENC_IS_MBC_WORD`.
    #[inline]
    pub fn is_mbc_word(self, s: &[u8], p: usize, end: usize) -> bool {
        self.is_code_word(self.mbc_to_code(s, p, end))
    }

    // regenc.c

    /// `onigenc_get_prev_char_head`.
    #[inline]
    pub fn get_prev_char_head(self, s: &[u8], start: usize, p: usize, end: usize) -> Option<usize> {
        if p <= start {
            return None;
        }
        Some(self.left_adjust_char_head(s, start, p - 1, end))
    }

    /// `onigenc_get_right_adjust_char_head`.
    pub fn get_right_adjust_char_head(self, s: &[u8], start: usize, p: usize, end: usize) -> usize {
        let q = self.left_adjust_char_head(s, start, p, end);
        if q < p { q + self.enclen(s, q, end) } else { q }
    }

    /// `onigenc_get_right_adjust_char_head_with_prev`.
    pub fn get_right_adjust_char_head_with_prev(
        self,
        s: &[u8],
        start: usize,
        p: usize,
        end: usize,
    ) -> (usize, Option<usize>) {
        let q = self.left_adjust_char_head(s, start, p, end);
        if q < p { (q + self.enclen(s, q, end), Some(q)) } else { (q, None) }
    }

    /// `onigenc_step_back`.
    pub fn step_back(self, s: &[u8], start: usize, p: usize, end: usize, n: usize) -> Option<usize> {
        let mut p = p;
        for _ in 0..n {
            if p <= start {
                return None;
            }
            p = self.left_adjust_char_head(s, start, p - 1, end);
        }
        Some(p)
    }

    /// `onigenc_step`: the position `n` characters after `p`, or `None` when
    /// fewer than `n` characters lie before `end`.
    pub fn step(self, s: &[u8], p: usize, end: usize, n: usize) -> Option<usize> {
        let mut q = p;
        for _ in 0..n {
            if q >= end {
                return None;
            }
            q += self.mbc_enc_len(s, q, end);
        }
        Some(q)
    }

    /// `onigenc_strlen`.
    pub fn strlen(self, s: &[u8], p: usize, end: usize) -> usize {
        let mut n = 0;
        let mut q = p;
        while q < end {
            let l = self.mbc_enc_len(s, q, end);
            q += l.max(1);
            n += 1;
        }
        n
    }

    /// `onigenc_with_ascii_strncmp`: the sign of the first difference of
    /// `ascii` from the characters at `p`, or 0 when they agree.
    pub fn with_ascii_strncmp(self, s: &[u8], p: usize, end: usize, ascii: &[u8]) -> i32 {
        let mut p = p;
        for &a in ascii {
            if p >= end {
                return Ordering::Greater as i32;
            }
            match CodePoint::from(a).cmp(&self.mbc_to_code(s, p, end)) {
                Ordering::Equal => p += self.enclen(s, p, end),
                o => return o as i32,
            }
        }
        0
    }

    /// `onigenc_ascii_is_code_ctype`.
    #[inline]
    pub fn ascii_is_code_ctype(code: CodePoint, ctype: u32) -> bool {
        code < 128 && (ASCII_CTYPE_TABLE[code as usize] & (1 << ctype)) != 0
    }
}

/// `OnigEncAsciiCtypeTable` of regenc.c.
pub static ASCII_CTYPE_TABLE: [u16; 256] = {
    let head: [u16; 128] = [
        0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x420c, 0x4209, 0x4208, 0x4208, 0x4208,
        0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008, 0x4008,
        0x4008, 0x4008, 0x4008, 0x4008, 0x4284, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0,
        0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x78b0, 0x78b0, 0x78b0, 0x78b0, 0x78b0, 0x78b0, 0x78b0, 0x78b0,
        0x78b0, 0x78b0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x7ca2, 0x7ca2, 0x7ca2, 0x7ca2, 0x7ca2,
        0x7ca2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2,
        0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x74a2, 0x41a0, 0x41a0, 0x41a0, 0x41a0, 0x51a0, 0x41a0, 0x78e2,
        0x78e2, 0x78e2, 0x78e2, 0x78e2, 0x78e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2,
        0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x70e2, 0x41a0, 0x41a0, 0x41a0,
        0x41a0, 0x4008,
    ];
    let mut t = [0u16; 256];
    let mut i = 0;
    while i < 128 {
        t[i] = head[i];
        i += 1;
    }
    t
};

/// The characters of each type.
pub static ASCII_TYPES: [crate::ast::BitSet; CTYPE_ASCII as usize + 1] = {
    let mut sets = [crate::ast::BitSet([0; 8]); CTYPE_ASCII as usize + 1];
    let mut i = 0;
    while i < 128 * sets.len() {
        let (c, ctype) = (i / sets.len(), i % sets.len());
        sets[ctype].0[c / 32] |= ((ASCII_CTYPE_TABLE[c] as u32 >> ctype) & 1) << (c % 32);
        i += 1;
    }
    sets
};

/// `ONIGENC_ASCII_CODE_TO_LOWER_CASE`.
#[inline]
pub fn ascii_to_lower(c: u8) -> u8 {
    c.to_ascii_lowercase()
}
