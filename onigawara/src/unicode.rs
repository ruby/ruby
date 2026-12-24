//! Unicode operations shared by compilation and matching. The generated
//! tables follow the Unicode version shipped with Ruby, including aliases.
#![forbid(unsafe_code)]

use crate::enc::{CTYPE_WORD, CaseFoldCodeItem, INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR};
use crate::error::{ONIGERR_INVALID_CHAR_PROPERTY_NAME, ONIGERR_TYPE_BUG};
use crate::utf8;

#[path = "tables.rs"]
mod tables;
use tables::*;

pub fn property(name: &[u8]) -> i32 {
    let mut key = [0; MAX_NAME];
    let mut n = 0;
    for &c in name {
        if matches!(c, b' ' | b'-' | b'_') {
            continue;
        }
        if !c.is_ascii() || n == MAX_NAME {
            return ONIGERR_INVALID_CHAR_PROPERTY_NAME;
        }
        key[n] = c.to_ascii_lowercase();
        n += 1;
    }
    NAMES
        .binary_search_by(|&(s, _)| s.cmp(&key[..n]))
        .map_or(ONIGERR_INVALID_CHAR_PROPERTY_NAME, |i| NAMES[i].1 as i32)
}

pub fn ranges(ctype: u32) -> Result<&'static [u32], i32> {
    RANGES.get(ctype as usize).copied().ok_or(ONIGERR_TYPE_BUG)
}

#[inline]
pub fn word(code: u32) -> bool {
    let Some(&page) = WORD_PAGE.get((code >> 12) as usize) else {
        return false;
    };
    WORD[page as usize][(code as usize >> 4) & 255] & (1 << (code & 15)) != 0
}

pub fn is_ctype(code: u32, ctype: u32) -> bool {
    if ctype == CTYPE_WORD {
        return word(code);
    }
    if code < 256 && ctype <= crate::enc::CTYPE_ASCII {
        return LATIN[code as usize] & (1 << ctype) != 0;
    }
    let Ok(r) = ranges(ctype) else { return false };
    let i = r[1..].chunks_exact(2);
    let (mut lo, mut hi) = (0, i.len());
    while lo < hi {
        let mid = (lo + hi) / 2;
        if code > r[2 * mid + 2] { lo = mid + 1 } else { hi = mid }
    }
    lo < i.len() && code >= r[2 * lo + 1]
}

const PREFIX: u16 = 1 << 15;

#[inline]
fn group(code: u32) -> u16 {
    let Some(&page) = GROUP_PAGE.get((code >> 8) as usize) else {
        return 0;
    };
    GROUP[page as usize][code as usize & 255]
}

#[inline]
fn single(id: u16) -> Option<&'static [u32; 4]> {
    SINGLE.get(usize::from(id & !PREFIX).wrapping_sub(1))
}

#[inline]
pub fn fold<'a>(s: &'a [u8], p: &mut usize) -> &'a [u8] {
    let start = *p;
    let (c, n) = utf8::decode(s, start, s.len());
    if n < -1 {
        *p = s.len();
        return &s[start..];
    }
    *p += n.max(1) as usize;
    let id = (group(c) & !PREFIX) as usize;
    if id == 0 {
        &s[start..*p]
    } else {
        &FOLD_BYTES[FOLD_OFFSETS[id - 1] as usize..FOLD_OFFSETS[id] as usize]
    }
}

/// Match a folded literal and return the last character's start and end.
#[inline]
pub fn match_fold(mut pat: &[u8], s: &[u8], mut p: usize) -> Option<(usize, usize)> {
    let mut prev = p;
    while !pat.is_empty() {
        prev = p;
        let b = *s.get(p)?;
        if b.is_ascii() {
            if b.to_ascii_lowercase() != pat[0] {
                return None;
            }
            p += 1;
            pat = &pat[1..];
        } else {
            pat = pat.strip_prefix(fold(s, &mut p))?;
        }
    }
    Some((prev, p))
}

pub fn apply_all(flag: u32, f: &mut dyn FnMut(u32, &[u32]) -> i32) -> i32 {
    for row in SINGLE {
        for j in 1..row.len() {
            if row[j] == 0 {
                break;
            }
            for k in 0..j {
                let r = f(row[j], &row[k..=k]);
                if r != 0 {
                    return r;
                }
                let r = f(row[k], &row[j..=j]);
                if r != 0 {
                    return r;
                }
            }
        }
    }
    if flag & INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR != 0 {
        for &(seq, from) in MULTI {
            for &c in from {
                let r = f(c, seq);
                if r != 0 {
                    return r;
                }
                for other in from {
                    if *other != c {
                        let r = f(c, std::slice::from_ref(other));
                        if r != 0 {
                            return r;
                        }
                    }
                }
            }
        }
    }
    0
}

fn variants(c: &u32) -> &[u32] {
    match single(group(*c)) {
        Some(row) => &row[..row.iter().position(|&x| x == 0).unwrap_or(row.len())],
        None => std::slice::from_ref(c),
    }
}

#[inline]
fn read(s: &[u8], at: usize) -> (u32, usize) {
    if s[at].is_ascii() {
        return (s[at] as u32, 1);
    }
    let (c, n) = utf8::decode(s, at, s.len());
    (
        c,
        match n {
            1.. => n as usize,
            -1 => 1,
            _ => s.len() - at,
        },
    )
}

// A prefix of a multi-character fold needs the full lookahead in
// alternatives(), even if its single-character variants have equal width.
#[inline]
fn fixed_variants(s: &[u8]) -> Option<(usize, u16, &'static [u32])> {
    let (c, len) = read(s, 0);
    let id = group(c);
    if id == 0 {
        return Some((len, id, &[]));
    }
    if id & PREFIX != 0 {
        return None;
    }
    let row = single(id)?;
    for &v in row {
        if v != 0 && utf8::encoded_len(v) != len as i32 {
            return None;
        }
    }
    Some((len, id, row))
}

#[inline]
pub(crate) fn fixed_fold(s: &[u8]) -> Option<&[u8]> {
    let (len, id, _) = fixed_variants(s)?;
    Some(if id == 0 {
        &s[..len]
    } else {
        &FOLD_BYTES[FOLD_OFFSETS[id as usize - 1] as usize..FOLD_OFFSETS[id as usize] as usize]
    })
}

pub(crate) fn skip_table(s: &[u8], map: &mut [u8; 256]) -> bool {
    map.fill((s.len() + 1) as u8);
    let mut p = 0;
    while p < s.len() {
        let Some((width, _, row)) = fixed_variants(&s[p..]) else { return false };
        if row.is_empty() {
            for (i, &byte) in s[p..p + width].iter().enumerate() {
                map[byte as usize] = (s.len() - p - i) as u8;
            }
        } else {
            for &v in row {
                if v == 0 {
                    break;
                }
                let mut buf = [0; 4];
                utf8::encode(v, &mut buf);
                for (i, &byte) in buf[..width].iter().enumerate() {
                    let entry = &mut map[byte as usize];
                    *entry = (*entry).min((s.len() - p - i) as u8);
                }
            }
        }
        p += width;
    }
    true
}

/// All byte lengths are relative to the first character, even for
/// alternatives where several input characters fold to the same key.
pub fn alternatives(s: &[u8], flag: u32, items: &mut [CaseFoldCodeItem]) -> i32 {
    let (c, len) = read(s, 0);
    let id = group(c);
    if id == 0 {
        return 0;
    }
    let multi = flag & INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR != 0;
    let mut n = 0;
    let mut add = |bytes: usize, codes: &[u32]| -> Result<(), i32> {
        let item = items.get_mut(n).ok_or(ONIGERR_TYPE_BUG)?;
        item.byte_len = bytes as i32;
        item.code_len = codes.len() as i32;
        item.code[..codes.len()].copy_from_slice(codes);
        n += 1;
        Ok(())
    };
    if let Err(err) = enumerate(s, c, id, len, multi, &mut add) {
        return err;
    }
    n as i32
}

fn enumerate(
    s: &[u8],
    c: u32,
    id: u16,
    mut len: usize,
    multi: bool,
    add: &mut impl FnMut(usize, &[u32]) -> Result<(), i32>,
) -> Result<(), i32> {
    let mut key = [c, 0, 0];
    if let Some(row) = single(id) {
        key[0] = row[0];
        for &x in row {
            if x == 0 {
                break;
            }
            if x != c {
                add(len, &[x])?;
            }
        }
    } else if id & !PREFIX != 0 {
        if !multi {
            return Ok(());
        }
        let (seq, from) = MULTI[(id & !PREFIX) as usize - SINGLE.len() - 1];
        for &x in variants(&seq[0]) {
            for &y in variants(&seq[1]) {
                if seq.len() == 2 {
                    add(len, &[x, y])?;
                } else {
                    for &z in variants(&seq[2]) {
                        add(len, &[x, y, z])?;
                    }
                }
            }
        }
        for &x in from {
            if x != c {
                add(len, &[x])?;
            }
        }
        return Ok(());
    }
    if multi && id & PREFIX != 0 {
        for i in 1..3 {
            if len >= s.len() {
                break;
            }
            let (next, width) = read(s, len);
            key[i] = single(group(next)).map_or(next, |row| row[0]);
            len += width;
            if let Ok(j) = MULTI_INDEX.binary_search_by(|&idx| MULTI[idx as usize].0.cmp(&key[..=i])) {
                for &x in MULTI[MULTI_INDEX[j] as usize].1 {
                    add(len, &[x])?;
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::enc::ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM;

    #[test]
    fn all_scalars() {
        let mut buf = [0; 4];
        let mut ranges = ranges(CTYPE_WORD).unwrap()[1..].chunks_exact(2).peekable();
        for c in 0..=0x10ffff {
            while ranges.peek().is_some_and(|r| c > r[1]) {
                ranges.next();
            }
            let expected = if c < 256 {
                LATIN[c as usize] & (1 << CTYPE_WORD) != 0
            } else {
                ranges.peek().is_some_and(|r| c >= r[0])
            };
            assert_eq!(word(c), expected, "{c:X}");
            let Some(ch) = char::from_u32(c) else { continue };
            let len = utf8::encode(c, &mut buf);
            assert_eq!(len, utf8::encoded_len(c));
            assert_eq!(len as usize, ch.len_utf8());
            assert_eq!(utf8::decode(&buf, 0, len as usize), (c, len));
            for end in 1..len as usize {
                assert_eq!(utf8::decode(&buf, 0, end).1, utf8::precise_len(&buf, 0, end));
                assert_eq!(fold(&buf[..end], &mut 0), &buf[..end]);
            }
        }
        assert!(!word(u32::MAX));
    }

    #[test]
    fn fold_equivalence() {
        let flag = INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR;
        let mut items = [CaseFoldCodeItem::default(); ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM];
        let bytes = |c: u32| char::from_u32(c).unwrap().to_string();
        let folded = |s: &str| {
            let mut p = 0;
            let mut result = Vec::new();
            while p < s.len() {
                result.extend_from_slice(fold(s.as_bytes(), &mut p));
            }
            result
        };
        assert_eq!(
            apply_all(flag, &mut |c, seq| {
                let a = bytes(c);
                let b: String = seq.iter().copied().map(bytes).collect();
                assert_eq!(folded(&a), folded(&b), "{c:X}");
                for (s, want) in [(&a, seq), (&b, &[c][..])] {
                    let n = alternatives(s.as_bytes(), flag, &mut items);
                    assert!(n > 0, "{s}");
                    assert!(
                        items[..n as usize]
                            .iter()
                            .any(|it| { it.byte_len as usize == s.len() && &it.code[..it.code_len as usize] == want }),
                        "{s} {want:?}"
                    );
                }
                0
            }),
            0
        );
    }

    #[test]
    fn property_indices() {
        for &(name, id) in NAMES {
            assert_eq!(property(name), id as i32);
            let r = ranges(id).unwrap();
            assert_eq!(r.len(), 1 + 2 * r[0] as usize);
            assert!(r[1..].chunks_exact(2).all(|pair| pair[0] <= pair[1]));
        }
    }
}
