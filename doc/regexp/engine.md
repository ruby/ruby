# Onigawara (鬼瓦)

Onigawara is named after the traditional Japanese roof tiles that guard buildings against evil spirits.

Onigawara is an experimental regular expression engine for Ruby written in Rust. Its parser and the passes over the syntax tree derive from Onigmo's `regparse.c` and `regcomp.c`. What matches is its own. The source lives in `onigawara/`.

The goal is to contain engine failures without corrupting memory. Onigawara identifies Ruby's encoding at the C boundary. It handles UTF-8, US-ASCII and ASCII-8BIT character operations in Rust. Other encodings still call Ruby's C function tables.

Both engines can be built into the same ruby. Each Regexp records which engine compiled it.

## Unicode tables

The UTF-8 decoder and Unicode lookup modules forbid unsafe code. Unicode property numbers, aliases and case mappings come from the same data and generators as Onigmo. Individual Latin-1 character tests preserve Ruby's classifications. Word boundaries use a bitmap with identical pages shared. The matcher borrows the folded bytes from a static table or from the subject.

When updating Unicode, run `make onigawara-unicode` from the build directory and commit `onigawara/src/tables.rs` with the C tables. Normal builds need no Unicode data files. Run `make onigawara-check CARGO=cargo` to check the generated tables and compare the engines. The Unicode workloads in `benchmark/regexp_engine.yml` cover scanning, word boundaries, case folding and compilation.

## Matching

There is no bytecode and no virtual machine. The compiler makes a list of operations from the syntax tree (`emit.rs`), which the first searches run as it is. Once a Regexp has searched about 300 bytes, counting each search as 64 more, Onigawara makes a plan from that list (`plan.rs`). The operations of a plan know what can follow them, so most patterns match without backtracking. Those that never go back need neither a stack nor a count of the steps, and run in a short loop of their own when a search starts. `Regexp#match?` has a plan of its own, without the loops at the start and at the end that do not change whether there is a match. After about 8,000 bytes it also makes a filter (`filter.rs`), which goes through the string a block of bytes at a time to find where a match can start. LLVM turns these loops into vector instructions, so they need no unsafe code. A match that takes long starts over and remembers where it failed.

A pattern that is compiled again, such as a literal with `#{}`, shares the operations, the plan and the filter if the source, the options and the encoding are the same (`cache.rs`).

## Building

The crate needs rustc 1.85.0 or later (edition 2024) and GNU make. It is
built by default on the same platforms as YJIT and ZJIT (x86-64 and arm64 on
macOS, Linux and BSD, not cross-compiling).

    ./configure --enable-onigawara                     # release build with rustc only
    ./configure --enable-onigawara=dev                 # debug build through cargo
    ./configure --enable-onigawara --with-regexp-engine=onigawara   # make it the default

On mswin it is built only when asked for, as a release build on x64 or arm64 with
GNU make:

    win32\configure.bat --with-gnu-make --enable-onigawara [--with-regexp-engine=onigawara]

At run time `--regexp-engine=onigmo|onigawara` selects the engine for new Regexp
objects. `ruby -v` shows `+ONIGAWARA` when Onigawara is selected.

When more than one Rust crate is enabled (YJIT, ZJIT, this engine), release
builds compile each crate as an rlib and combine them through `ruby.rs` into
one static library, as before.

## Testing

    make onigawara-check CARGO=cargo                              # Rust and Ruby regexp tests on Onigawara
    make check RUN_OPTS=--regexp-engine=onigawara SPECOPTS='-T --regexp-engine=onigawara'

`test/lib/regexp_engine_support.rb` tells tests which engine is active.
`EnvUtil.invoke_ruby` passes `--regexp-engine` on to child processes.

`test/ruby/test_regexp_engines.rb` compiles the regexp literals of the
regexp tests with both engines and compares the groups, the names, the
options and the errors, through `Bug::Regexp.compile_info`. Matching is compared by fuzzing, and
performance by a set of workloads:

    ruby tool/regexp-fuzz.rb --ruby=./ruby --seeds=1..8 --count=5000 [--encodings]
    ruby tool/regexp-fuzz.rb --ruby=./ruby --backrefs --encodings
    benchmark-driver benchmark/regexp_engine.yml \
      -e 'onigmo::./ruby --regexp-engine=onigmo' -e 'onigawara::./ruby --regexp-engine=onigawara'

## Resource limits

Onigawara applies these experimental limits separately to each compilation and search. They can reject valid patterns and long matches that Onigmo accepts.

| Resource | Limit |
| --- | --- |
| Pattern after Ruby preprocessing | 4 MiB |
| Tree node lengths plus range and backreference capacities | 64 MiB |
| Token reads and compiler visits combined | 16,777,216 with a five-second check every 1,024 visits |
| Operations with the strings and the sets that they use | 64 MiB |
| Backtracking stack | 256 MiB |
| Bits that remember failures | 64 MiB plus one byte for a flat table or 16,384 sparse chunks of up to 8 KiB each |
| Matching across all candidate start positions | 536,870,912 steps |

Compilation, stack and memory limits raise `RegexpError`. The step limit and elapsed match timeout raise `Regexp::TimeoutError`. An explicit instance or global timeout takes precedence over the five-second fallback. The fallback starts at the first interrupt check and leaves the Ruby timeout getters unchanged.

These checks are cooperative. One operation or filter can scan many bytes between checks. Each search in a `scan` or `gsub` has its own budget. Tree size is checked between expressions and tree passes. The memory figures exclude unused node slots, allocator overhead, temporary buffers and Ruby objects. The C encoding layer and FFI remain part of the trusted code. Applications needing hard limits should isolate the work in a process with memory and time limits.

## Regression coverage

`make onigawara-check CARGO=cargo` runs the Rust tests and both Ruby regexp test files. The corpus in `test/ruby/regexp_corpus.rb` uses original examples from several regexp dialects. Tests check positive and negative matches under the selected engine. Unsupported syntax has explicit error expectations.

| Public report | Related checks |
| --- | --- |
| [Ruby CVE-2026-89078](https://www.ruby-lang.org/en/news/2026/10/23/regexp-fixes-for-gitlab-cves/) | Parser cleanup in `test_alternation_compile_error_no_memory_leak` |
| [Ruby CVE-2026-93577 and CVE-2026-97229](https://www.ruby-lang.org/en/news/2026/10/23/regexp-fixes-for-gitlab-cves/) | `test_too_big_compiled_program_length` |
| [Ruby CVE-2026-110264](https://www.ruby-lang.org/en/news/2026/10/23/regexp-fixes-for-gitlab-cves/) | `test_too_many_range_repeat` and `test_too_many_null_check` |
| [Ruby GHSA-wpqw-5qxg-m68r and GHSA-pvgc-g7gj-pv6h](https://www.ruby-lang.org/en/news/2026/11/18/multiple-vulnerabilities-in-regexp-and-string/) | `test_ignorecase_literal_search_at_end_of_string` and `test_backref_ignorecase_at_end_of_string` |
| [Go CVE-2022-41715](https://pkg.go.dev/vuln/GO-2022-1039) | `tree_size_includes_range_and_backreference_storage` |
| [Go CVE-2022-24921](https://pkg.go.dev/vuln/GO-2021-0347) | `test_invalid_free_at_parse_depth_limit_over` and the machine stack check |

The reports describe failure modes in the original implementations. The checks exercise related behavior in Onigawara.

## Status

Measured on 2027-01-02:

* `make check` passes with Onigawara on arm64 Linux, in a build that checks for
  overflows. So do `make btest`, `test-basic`, `test-all` and `test-spec` on
  arm64 mswin, but for a test of the size of the console, which has no regexp.
* On eleven benchmarks of ruby-bench with YJIT on x64 mswin, Ruby is 1.23 times
  as fast with Onigawara as with Onigmo (geometric mean, medians of 13 rounds).
  tinygql gains the most (1.50 times), and etanni is the only one that does not
  (0.98 times). The peak memory is the same on average, and 1.17 times as large
  for mail, where fewer allocations start the GC less often. On arm64 mswin Ruby
  is 1.36 times as fast on ten of them (one round).
* A Regexp takes 714 bytes on average once it is compiled (916 with Onigmo), and
  2,718 bytes after it has searched a lot (1,528 with Onigmo), for the 4,854
  regexp literals of gems and of the standard library.

## Open problems

Problems found while porting. Each one needs a decision before Onigawara can become the default or Onigmo can be removed.

1. **Platforms.** Rust code is built only where YJIT is (`JIT_TARGET_OK` in
   `configure.ac`), and on mswin only for x64 and arm64 with GNU make. There is no Rust
   build for mswin with nmake or on x86, for mingw or cygwin, for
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
8. **Deep patterns overflow the machine stack.** Parsing and the tree
   passes recurse once per nesting level, up to the parse depth
   limit of 4096. Threads may run on 128KB machine stacks (M:N threads),
   where Onigmo compiles up to 199 nested groups and then relies on Ruby
   turning the overflow into SystemStackError by longjmp from its SIGSEGV
   handler. That cannot cross Rust frames, so Onigawara compares its
   frame address with a limit taken from the execution context and returns
   before the stack runs out; C raises SystemStackError. Its frames are
   larger than Onigmo's, so it stops at 104 nested groups in such a thread.
   Matching Onigmo needs smaller frames or an explicit stack in the parser.
   On the main thread both engines reach the parse depth limit.
9. **Changes to Onigmo have to be ported.** While both engines are built, a
   change of what `regparse.c` accepts or of what matches needs the same
   change in `onigawara/src`, or `test_compiled_form` and the fuzzer report a
   difference. Moving from the master of 2026-11-19 to that of 2026-11-26
   brought 24 commits to these files, and 11 of them needed a change in Onigawara.
