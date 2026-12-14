# Onigawara (鬼瓦)

Onigawara is named after the traditional Japanese roof tiles that guard buildings against evil spirits.

Onigawara is an experimental regular expression engine for Ruby written in Rust. Its parser, compiler and matcher derive from Onigmo's `regparse.c`, `regcomp.c` and `regexec.c`. The source lives in `onigawara/`.

The goal is that a defect in the engine ends in a Ruby exception or a crash
instead of memory corruption. The encoding layer (`OnigEncodingType`,
`enc/*.c`, `regenc.c`) stays in C and is called through its function table.

Both engines can be built into the same ruby.
Each Regexp records which engine compiled it.

## Building

The crate needs rustc 1.85.0 or later (edition 2024) and GNU make. It is
built by default on the same platforms as YJIT and ZJIT (x86-64 and arm64 on
macOS, Linux and BSD, not cross-compiling).

    ./configure --enable-onigawara                     # release build with rustc only
    ./configure --enable-onigawara=dev                 # debug build through cargo
    ./configure --enable-onigawara --with-regexp-engine=onigawara   # make it the default

On mswin it is built only when asked for, as a release build on x64 with GNU
make:

    win32\configure.bat --with-gnu-make --enable-onigawara [--with-regexp-engine=onigawara]

At run time `--regexp-engine=onigmo|onigawara` selects the engine for new Regexp
objects. `ruby -v` shows `+ONIGAWARA` when Onigawara is selected.

When more than one Rust crate is enabled (YJIT, ZJIT, this engine), release
builds compile each crate as an rlib and combine them through `ruby.rs` into
one static library, as before.

## Testing

    make onigawara-check                              # cargo test and test_regexp.rb on Onigawara
    make check RUN_OPTS=--regexp-engine=onigawara SPECOPTS='-T --regexp-engine=onigawara'

`test/lib/regexp_engine_support.rb` tells tests which engine is active.
`EnvUtil.invoke_ruby` passes `--regexp-engine` on to child processes.

`test/ruby/test_regexp_engines.rb` compiles the regexp literals of the
regexp tests with both engines and compares the programs byte for byte,
through `Bug::Regexp.compile_info`. Matching is compared by fuzzing, and
performance by a set of workloads:

    ruby tool/regexp-fuzz.rb --ruby=./ruby --seeds=1..8 --count=5000 [--encodings]
    ruby tool/regexp-fuzz.rb --ruby=./ruby --backrefs --encodings
    benchmark-driver benchmark/regexp_engine.yml \
      -e 'onigmo::./ruby --regexp-engine=onigmo' -e 'onigawara::./ruby --regexp-engine=onigawara'

## Status

Measured on x64 mswin (clang-cl, YJIT) on 2026-11-26:

* The programs and optimizer choices are identical to Onigmo's for the
  regexp literals of the test suite in six encodings.
* `make check` passes, and so does `make test-all` on Onigawara
  (41,288 tests).
* Fuzzing 32 seeds of 5,000 patterns, each matched against several
  subjects, in seven encodings found no difference in the results. One
  pattern with an absent operator hit the fuzzer's time limit on Onigawara only, taking 13 seconds against Onigmo's 10.
* On 2026-10-31, on a machine that was not idle, the workloads above took
  0.83 times as long as on Onigmo (geometric mean of 14). Without the three
  literal searches, which Onigawara does with word-sized compares,
  they took about 1.08 times as long, and compiling about 1.2 times.

## Open problems

Problems found while porting. Each one needs a decision before Onigawara can become the default or Onigmo can be removed.

1. **Platforms.** Rust code is built only where YJIT is (`JIT_TARGET_OK` in
   `configure.ac`), and on mswin only for x64 with GNU make. There is no Rust
   build for mswin with nmake or on x86 and arm64, for mingw or cygwin, for
   cross-compiling, or for ppc64le, s390x, riscv64, armv7 and i686. Removing
   Onigmo needs all of these, plus `ld -r` and `objcopy` on each ELF platform
   for the partial link in `defs/jit.mk`.
2. **Minimum rustc.** The crate uses edition 2024 (rustc 1.85.0) like ZJIT,
   while YJIT still builds with 1.58.0. Once Onigmo is removed, 1.85.0
   becomes the minimum for every Ruby build, which distributions must ship.
   RHEL 8.10, 9.8 and 10.2 have 1.92.0 in AppStream, but outside the
   "Development Tools" group, so building Ruby there needs one more package.
   Rust Toolset moves with each minor release (from 1.75 to 1.92 during
   8.10), so a system pinned to an older one may lack 1.85.
3. **Two regexp parsers already exist.** Prism parses regexp literals with
   its own `prism/regexp.c` to extract named captures and to report syntax
   errors with copies of Onigmo's messages, while `prism_compile.c` still
   compiles the literal with the engine to raise SyntaxError. parse.y takes
   names from the engine. A third parser must agree with both on what is a
   named capture and what is an error.
4. **Public C API exposes engine types.** `rb_reg_prepare_re` returns a
   `regex_t *`, and `rb_reg_onig_match` hands one to a callback that is
   expected to call `onig_search` or `onig_match` itself (strscan and
   racer-rb do). `RREGEXP_PTR` returns the `regex_t` embedded in the object
   slot. `onig_new`, `onig_search` and the `onig_region_*` functions are used
   by panko_serializer and strscan. These need a C shim over Onigawara.
5. **The encoding layer depends on the engine.** `enc/unicode.c`,
   `enc/euc_jp.c` and `enc/shift_jis.h` call `onig_is_in_code_range`, which
   is defined in `regcomp.c`.
6. **`tool/lib/envutil.rb` is a copy** of ruby/test-unit-ruby-core. The
   `--regexp-engine` propagation has to go upstream as well.
7. **The JIT panic hooks abort on any panic.** YJIT (`yjit/src/yjit.rs`)
   and ZJIT (`zjit/src/cruby.rs`) replace the process-wide panic hook with
   one that calls `rb_bug()`. The hook runs before unwinding starts, so with
   a JIT enabled a panic in this engine aborts the process even though the
   FFI boundary catches it. The crates linked into one ruby need a shared
   hook that knows which component panicked.
8. **Deep patterns overflow the machine stack.** Parsing, the tree passes
   and the optimizer recurse once per nesting level, up to the parse depth
   limit of 4096. Threads may run on 128KB machine stacks (M:N threads),
   where Onigmo compiles up to 199 nested groups and then relies on Ruby
   turning the overflow into SystemStackError by longjmp from its SIGSEGV
   handler. That cannot cross Rust frames, so Onigawara compares its
   frame address with a limit taken from the execution context and returns
   before the stack runs out; C raises SystemStackError. Its frames are
   larger than Onigmo's, so it stops at 104 nested groups in such a thread.
   Matching Onigmo needs smaller frames or an explicit stack in the parser.
   On the main thread both engines reach the parse depth limit.
9. **Every change to Onigmo has to be ported.** While both engines are
   built, a fix to `regparse.c`, `regcomp.c` or `regexec.c` needs the same
   change in `onigawara/src`, or `test_compiled_form` and the fuzzer report a
   difference. Moving from the master of 2026-11-19 to that of 2026-11-26
   brought 24 commits to these files, and 11 of them needed a change in Onigawara.
