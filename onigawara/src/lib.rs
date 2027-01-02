//! Onigawara, a regular expression engine for CRuby derived from Onigmo.
//!
//! The parser, compiler, matcher and built-in UTF-8, US-ASCII and ASCII-8BIT
//! operations live here. Other encodings use Ruby's C function tables.
//! Unsafe code is confined to the modules that talk to C.

#![deny(unsafe_code)]
// The port keeps the control flow of the C code so that the two can be read
// side by side, which these lints would rewrite.
#![allow(clippy::collapsible_match, clippy::needless_late_init)]

pub mod ast;
pub mod data;
mod cache;
mod cache_table;
pub mod compile;
mod emit;
pub mod enc;
pub mod error;
pub mod exec;
mod ffi;
mod filter;
mod linear;
pub mod names;
pub mod parser;
mod plan;
mod scan;
mod set;
pub mod syntax;
mod unicode;
mod utf8;

pub use ffi::*;
