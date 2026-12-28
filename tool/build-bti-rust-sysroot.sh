#!/bin/sh
# Builds a Rust standard library with BTI landing pads, for building YJIT and
# ZJIT on AArch64.  Without it the linker drops BTI from the whole ruby binary,
# because the standard library shipped with rustc does not have it.
#
# usage: tool/build-bti-rust-sysroot.sh RUST_SOURCE_DIR OUTPUT_DIR
#
# RUST_SOURCE_DIR holds library/ and vendor/, for the same version as rustc.
set -eu
[ $# = 2 ] || { echo "usage: $0 RUST_SOURCE_DIR OUTPUT_DIR" >&2; exit 1; }
src=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
triple=$(rustc -vV | sed -n 's/^host: //p')

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir src .cargo
printf '[package]\nname = "sysroot-build"\nversion = "0.0.0"\nedition = "2021"\n[lib]\n[workspace]\n' > Cargo.toml
: > src/lib.rs
printf '[source.crates-io]\nreplace-with = "vendored"\n[source.vendored]\ndirectory = "%s/vendor"\n' "$src" > .cargo/config.toml

RUSTC_BOOTSTRAP=1 __CARGO_TESTS_ONLY_SRC_ROOT="$src/library" \
RUSTFLAGS="-Z branch-protection=bti,pac-ret -C embed-bitcode=yes" \
    cargo build --release --offline --target "$triple" \
    -Z build-std=std,panic_unwind,panic_abort

lib="$out/lib/rustlib/$triple/lib"
mkdir -p "$lib"
rm -f "$lib"/*.rlib
cp "target/$triple/release/deps/"*.rlib "$lib/"
rm "$lib"/libsysroot_build*

cat <<MSG

Configure ruby with:
  RUSTC='env RUSTC_BOOTSTRAP=1 rustc' \\
  rustc_flags='--sysroot=$out -Z branch-protection=bti,pac-ret' \\
  ./configure ...
MSG
