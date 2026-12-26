# NEWS for Ruby 4.1.0

This document is a list of user-visible feature changes
since the **4.0.0** release, except for bug fixes.

Note that each entry is kept to a minimum, see links for details.

## Language changes

* `super` in a module method that was called via `super` from a refinement
  method now works correctly.
  [[Feature #22309]]

* The check `super` does after switching what `self` is within a method is
  amended for type and memory safety. Part of the check is now performed
  after looking up the super method.
  [[Bug #22562]]

* `Module#clone` and `Module#dup` no longer rewrite the lexical scope of
  copied methods. Constants and class variables resolve through the
  original class, consistent with inheritance and mixins.
  [[Feature #21981]]

* A trailing comma is allowed in method parameters, as in
  `def foo(a, b,)`.  [[Feature #19107]]

* `def foo(&nil)` declares that the method accepts no block.
  [[Feature #19979]]

* `alias` and `Module#alias_method` in a module emit a deprecation warning
  when the original method is not a method of the module or its ancestors
  and is only found through the fallback to `Object`. The fallback will be
  removed in Ruby 4.3, and such an alias will raise a `NameError`.
  [[Bug #22276]]

* `alias` and `Module#alias_method` emit a deprecation warning when the
  original method is defined in a prepended module. This behavior will
  be removed in Ruby 4.3, and alias lookup will start at the origin
  class (after prepended modules).
  [[Bug #22273]]

* The "ambiguous `/`" warning for `foo /x/` was removed.  [[Bug #21994]]

## Core classes updates

Note: We're only listing outstanding class updates.

* AbstractMethodError

    * A new exception class, for calls to unimplemented abstract methods.
      [[Feature #18915]]

* Array

    * `Array#index`, `Array#find_index`, and `Array#rindex` accept an
      `offset` keyword argument to specify where to start searching.
      [[Feature #17056]]
    * `Array#pack` accepts new formats `R` and `r` for unsigned and signed
      LEB128 encoded integers. [[Feature #21785]]
    * `Array#pack` accepts new formats `x!` and `@!` to align the current
      offset to a byte boundary or to the ABI alignment of another
      directive. [[Feature #22185]]
    * `Array#sort`, `Array#sort!`, `Array#sort_by!`, `Array#min`, and
      `Array#max` now use a built-in mergesort instead of the system's
      `qsort_r`, which is unsafe in certain cases. The order of equal
      elements and the comparisons made, which are not guaranteed,
      may change. [[GH-21038]] [[GH-21100]]

* Dir

    * `Dir.glob` supports `***/` for recursive matching that follows
      directory symbolic links, stopping at links to ancestor directories.
      [[Feature #17548]]
    * `Dir.mkdir` and `Dir.rmdir` accept a `parents:` keyword to make or
      remove parent directories, and `Dir.rmdir` also accepts an
      `ignore_non_empty:` keyword.  These features are still experimental.
      [[Feature #22312]]
    * `Dir.mkdir` accepts a `perm:` keyword.  [[Feature #22312]]
    * `Dir.scan` and `Dir#scan` are added.  They return the entry names
      with their file types.  [[Feature #21800]]

* ENV

    * `ENV.fetch_values` is added. It returns an array of values for the
      given names, raising `KeyError` for missing names unless a block is
      given. [[Feature #21781]]

* Enumerable

    * `Enumerable#sort`, `Enumerable#sort_by`, `Enumerable#min`,
      `Enumerable#max`, `Enumerable#min_by`, and `Enumerable#max_by`
      now use a built-in mergesort instead of the system's
      `qsort_r`, which is unsafe in certain cases. The order of equal
      elements and the comparisons made, which are not guaranteed, may
      change. [[GH-21038]] [[GH-21100]]

* Enumerator::Lazy

    * `Enumerator::Lazy#tap_each` is added.  [[Feature #21520]]

* File

    * `File.unlink` and `File.delete` accept a `recursive:` keyword to
      remove directories and their contents.  By default they do not cross
      file system boundaries; pass `one_file_system: false` to do so.
      This feature is still experimental.
      [[Feature #22312]] [[Feature #22726]]

* Fiber::Scheduler

    * The `fiber_interrupt` hook is now required. Schedulers which do not
      implement it can no longer be installed with `Fiber.set_scheduler`.
      [[GH-18513]]

* GC

    * `GC.stat` accepts a `process:` keyword. `GC.stat` and
      `GC.stat(process: false)` report the current Ractor's object space.
      With the default collector, `GC.stat(process: true)` reports cumulative
      collection counts and measured marking/sweeping CPU time across Ractors,
      including history from destroyed object spaces, without requesting a
      stop-the-world snapshot. It also reports the `:page_pool_arenas`,
      `:page_pool_arenas_freed`, `:page_pool_total_pages` and
      `:page_pool_discarded_pages` keys, which the Ractor data does not
      include. `GC.count` and `GC.total_time` retain their current-Ractor
      behavior. [[GH-18976]] [[GH-19383]]
    * `GC.stat` reports a new key, `:global_gc_count`: the number of
      stop-the-world global garbage collection cycles that collected the
      current Ractor's heap, whichever Ractor started them. The new key
      `:global_gc_invocation_count` reports the global collections that the
      current Ractor started. `GC.stat(:global_gc_count, process: true)`
      reports the number of global collections in the process, including
      those started by terminated Ractors.
      [[GH-18364]] [[GH-19147]] [[GH-19383]]
    * A global garbage collection is not counted in `:major_gc_count`.
      `:count` equals `:minor_gc_count` plus `:major_gc_count` plus
      `:global_gc_count` in both the Ractor and the process data. In the
      process data each global collection counts once. When another Ractor's
      object space exists, including one left by a terminated Ractor that is
      not yet absorbed, or one was absorbed since the last global collection,
      `GC.start` runs a global collection by default, so it increments
      `:global_gc_count` rather than `:major_gc_count`; pass `global: false`
      for a local major collection. [[GH-19147]]
    * Global compaction no longer counts overlapping CPU intervals in scalar GC
      timing statistics. Profiler wall-time intervals are unchanged.
      [[GH-18976]]
    * `GC.stat` reports the new key `:collectible_wb_unprotected_objects`.
      `:heap_allocatable_slots` was replaced by `:heap_allocatable_bytes`.
      [[GH-19890]] [[GH-16508]]
    * On 64-bit platforms, the default GC has 12 size pools instead of 5,
      as reported by `GC.stat_heap`.  [[GH-16282]]
    * `GC.latest_gc_info(:retained_weak_references_count)` was removed.
      [[Feature #21084]]
    * `GC.auto_compact` is now experimental.  Enabling it with
      `GC.auto_compact = true` emits a warning in the `:experimental`
      category.  [[Feature #22782]]

* GC::Profiler

    * `GC::Profiler.configure(max_records:)` is added.  The records are kept
      up to 4096 by default.  [[GH-17502]]
    * `GC::Profiler.raw_data` accepts `limit:` and `since:` keywords, and
      reports wall-clock times.  [[GH-17502]] [[GH-17431]]

* Hash

    * `Hash.ruby2_keywords_hash?` and `Hash.ruby2_keywords_hash` are
      deprecated and will be removed in Ruby 4.5. [[Feature #22205]]

* Integer

    * `Integer#bit_count` is added. It returns the number of `1` bits in the
      binary representation of a non-negative integer (its population count).
      [[Feature #20163]]

* IO::Buffer

    * `IO::Buffer` no longer emits an experimental warning. It is still
      experimental, and the interface may change. [[Feature #22274]]

    * `read`, `write`, `pread`, and `pwrite` now perform one IO operation using
      `(offset, length)`, where `length` is the maximum transfer size. Short
      transfers are returned directly. [[GH-18483]]

    * The corresponding fiber scheduler hooks are no longer experimental and
      now use the same `(offset, length)` argument order and single-operation
      semantics. [[GH-18483]]

    * `IO::Buffer#advance`, `IO::Buffer#bit_count`, `IO::Buffer#source` and
      `IO::Buffer::MAP_ALIGNMENT` are added.  [[Feature #21700]]

    * `IO::Buffer::LOCKED` was removed. [[GH-18429]]

* Kernel

    * `Kernel#autoload_relative` and `Module#autoload_relative` are added.
      These methods work like `autoload`, but resolve the file path relative
      to the file where the method is called, similar to `require_relative`.
      This makes it easier to autoload constants from files in the same
      directory without hardcoding absolute paths or manipulating `$LOAD_PATH`.
      [[Feature #15330]]

* MatchData

    * `MatchData#integer_at` is added.  It converts the matched substring to
      integer and return the result.  [[Feature #21932]]

* Method, UnboundMethod, Proc

    * `Method#source_range`, `UnboundMethod#source_range` and
      `Proc#source_range` are added.  [[Feature #21998]]
    * `Method#syntax_tree`, `UnboundMethod#syntax_tree` and
      `Proc#syntax_tree` are added.  [[Feature #21795]]

* Module

    * `Module#descendants` is added.  It returns an array of classes and
      modules that have the receiver in their ancestors.  [[Feature #9779]]
    * `Module#ruby2_keywords` and top-level `ruby2_keywords` are
      deprecated and will be removed in Ruby 4.4.  [[Feature #22205]]
    * `Module#method_defined?` now accepts a third optional argument to also
      match private methods.  [[Feature #22297]]

* ObjectSpace

    * `ObjectSpace._id2ref` was removed.  [[Feature #22135]]

* Proc

    * `Proc#refined` is added. It returns a new `Proc` that behaves like the
      receiver but with the refinements activated by the given modules
      in effect inside its body, without affecting the original `Proc`.
      [[Feature #22097]]
      It can be called with no arguments and chained.  [[Feature #22213]]
    * `Proc#ruby2_keywords` is deprecated and will be removed in Ruby 4.4.
      [[Feature #22205]]

* Ractor

    * `Ractor.new` now isolates its block the way `Ractor.shareable_proc`
      does: the block may read outer local variables that are never reassigned
      and refer to shareable objects, instead of raising
      `Ractor::IsolationError` for any outer variable.  [[Feature #22444]]

    * `Ractor::Port#receive`, `Ractor.receive` and `Ractor.select` accept a
      `timeout:` keyword argument (in seconds) and return `nil` once it passes.
      `timeout: 0` never blocks: it takes a message if one is already queued
      and returns `nil` otherwise.  [[Feature #22255]]

    * `Ractor#alive?` is added. It returns `false` once the ractor has
      terminated. [[Feature #22441]]

    * Non-main Ractors can read class variables with shareable values.
      [[Feature #21942]]

* Range

    * `Range#clamp` is added. It returns a new `Range` instance whose
      begin and end values are clamped to the given bounds. [[Feature #22175]]

* Regexp

    * All instances of `Regexp` are now frozen, not just literals.
      Subclasses of `Regexp` are not frozen for compatibility.
      [[Feature #8948]]

* RubyVM::InstructionSequence

    * `RubyVM::InstructionSequence.load_from_binary` accepts optional `file`
      and `path` arguments.  [[Feature #17593]] [[Feature #22395]]

* Set

    * A deprecated behavior, `Set#to_set`, `Range#to_set`, and
      `Enumerable#to_set` accepting arguments, was removed.  [[Feature #21390]]

* String

    * `String#unpack` and `String#unpack1` accept new formats `R` and `r`
      for unsigned and signed LEB128 encoded integers. [[Feature #21785]]
    * `String#unpack` and `String#unpack1` accept a new format `^` that
      returns the current offset.  Useful when combined with variable
      width formats like LEB128. [[Feature #21796]]
    * `String#unpack` and `String#unpack1` accept new formats `x!` and
      `@!` to align the current offset to a byte boundary or to the ABI
      alignment of another directive. [[Feature #22185]]
    * `String#unpack` and `String#unpack1` accept a negative `offset:`.
      [[Feature #21979]]
    * Basic bit operations are added. `String#bit_get`, `String#bit_set?`,
      `String#bit_set`, `String#bit_clear`, `String#bit_flip` and
      `String#bit_count` handle individual bits, and `String#bitwise_not`,
      `String#bitwise_and`, `String#bitwise_or`, `String#bitwise_xor`
      (with their `!` variants) handle whole strings. [[Feature #22118]]
    * `String#bit_set`, `String#bit_clear`, `String#bit_flip` and
      `String#bit_count` accept a bit region.  [[Feature #22279]]
    * `String#bit_get` also reads a bit region as an Integer with
      `offset, length` or a Range. [[Feature #22483]]
    * `String#bit_put` is added. It writes an Integer into a bit region
      and is the writer for `String#bit_get`. [[Feature #22549]]
    * `String#bit_index` finds the next bit of a given value.
      [[Feature #22482]]
    * Update Unicode to Version 18.0.0 and Emoji Version 18.0.
      [[Feature #22010]] (also applies to Regexp)
    * `String#tr` now accept a Hash for multi-character replacement.
      [[Feature #22238]]
    * `String#crypt` is deprecated and will be removed in Ruby 4.2.
      You can use the string-crypt gem for a `String#crypt` that doesn't
      warn, or preferably switch to the bcrypt or argon2 gem to use a
      more secure password hash algorithm.
      [[Feature #22611]]

* Symbol

    * `Symbol#to_s` now returns a frozen string. [[Feature #22137]]

* Thread

    * Assigning `nil` with `Thread#thread_variable_set` now deletes the
      thread-local variable. [[Feature #19333]]

* Thread::Monitor

    * `Monitor` is now a core class, `Thread::Monitor`, available without
      `require "monitor"`.  [[Feature #21788]]

* Thread::Backtrace::Location

    * `Thread::Backtrace::Location#source_range` is added. It returns a
      `Ruby::SourceRange` for the Ruby expression associated with the frame.
      [[Feature #22212]]
    * `Thread::Backtrace::Location#syntax_tree` is added.  [[Feature #21795]]

## Stdlib updates

* OpenSSL

    * `OpenSSL::PKey::PKey#encapsulate` and `OpenSSL::PKey::PKey#decapsulate`
      are added for key encapsulation mechanisms.  With OpenSSL 3.5 or
      later, they work with the post-quantum ML-KEM.  [[GH-openssl #1062]]
    * `OpenSSL::HPKE` is added for Hybrid Public Key Encryption (RFC 9180).
      It requires OpenSSL 3.2 or later.  [[GH-openssl #1061]]

* Psych

    * An experimental libfyaml backend has been added.  It is only
      enabled when psych is built with `--enable-libfyaml`, and the
      default libyaml backend remains unchanged otherwise.  It is not
      supported on Windows.  [[GH-psych #805]]

* Ruby::Prism

    * `Ruby::Prism` is added.  It is the prism parser built into the
      interpreter, i.e., the very parser that parsed the running program,
      independent of the prism gem.  It is autoloaded.
      `Method#syntax_tree` and others return its nodes.  Its API may change
      between Ruby minor versions; use the `prism` gem unless you need the
      parser of the running interpreter.  [[Feature #22379]]

* RubyGems

    * Gems can be signed with the post-quantum ML-DSA.  `gem cert --build`
      creates an ML-DSA-65 key by default, or an RSA key when OpenSSL does
      not support ML-DSA, and `gem cert -A` also accepts `ML-DSA-44` and
      `ML-DSA-87`.  Installing such gems with `-P` requires OpenSSL 3.5 or
      later.  [[GH-rubygems #9697]] [[GH-rubygems #10174]]
    * RubyGems and Bundler accept an ML-DSA client certificate in
      `ssl_client_cert`.  [[GH-rubygems #9615]] [[GH-rubygems #9637]]

* Shellwords

    * `Shellwords.split` now removes backslash-newline pairs in unquoted and
      double-quoted text.  A line continuation on its own no longer produces
      an argument. [[GH-shellwords #55]]

* Socket

    * On mswin, hostname resolution runs in a dedicated thread as on the
      pthread platforms.  `Addrinfo.getaddrinfo` now honors `timeout:`, and
      `Timeout`, `Thread#kill` and `Thread#raise` can stop a thread waiting
      for it. [[GH-19553]]

    * When Ruby is built with `--disable-ipv6`, hostname resolution now
      returns IPv4 addresses only, and `Socket.ip_address_list` no longer
      includes IPv6 addresses.  Operations that specify an IPv6 address, such
      as `TCPSocket.new("::1", port)`, now fail with
      `Socket::ResolutionError`.  [[Bug #22545]]

We only list stdlib changes that are notable feature changes.

Other changes are listed in the following sections. We also listed release
history from the previous bundled version that is Ruby 4.0.0 if it has GitHub
releases.

### The following bundled gems are promoted from default gems.

* prism 2.3.0
  * 1.7.0 to [v1.8.0][prism-v1.8.0], [v1.8.1][prism-v1.8.1], [v1.9.0][prism-v1.9.0], [v2.0.0.rc1][prism-v2.0.0.rc1], [v2.0.0.rc2][prism-v2.0.0.rc2], [v2.0.0][prism-v2.0.0], [v2.1.0][prism-v2.1.0], [v2.2.0][prism-v2.2.0], [v2.3.0][prism-v2.3.0]
* tsort 0.2.0
* win32-registry 0.1.2

### The following bundled gems are removed.

* net-ftp 0.3.9
* net-pop 0.1.2

They are still available on rubygems.org and can be installed with
`gem install`.  [[Feature #21835]]

### The following default gems are updated.

* RubyGems 4.1.4
  * 4.0.3 to [v4.0.4][RubyGems-v4.0.4], [v4.0.5][RubyGems-v4.0.5], [v4.0.6][RubyGems-v4.0.6], [v4.0.7][RubyGems-v4.0.7], [v4.0.8][RubyGems-v4.0.8], [v4.0.9][RubyGems-v4.0.9], [v4.0.10][RubyGems-v4.0.10], [v4.0.11][RubyGems-v4.0.11], [v4.0.12][RubyGems-v4.0.12], [v4.0.13][RubyGems-v4.0.13], [v4.0.14][RubyGems-v4.0.14], [v4.0.15][RubyGems-v4.0.15], [v4.0.16][RubyGems-v4.0.16], [v4.0.17][RubyGems-v4.0.17], [v4.0.18][RubyGems-v4.0.18], [v4.0.19][RubyGems-v4.0.19], [v4.0.20][RubyGems-v4.0.20], [v4.0.21][RubyGems-v4.0.21], [v4.0.22][RubyGems-v4.0.22], [v4.0.23][RubyGems-v4.0.23], [v4.0.24][RubyGems-v4.0.24], [v4.0.25][RubyGems-v4.0.25], [v4.0.26][RubyGems-v4.0.26], [v4.1.0.beta1][RubyGems-v4.1.0.beta1], [v4.1.0.beta2][RubyGems-v4.1.0.beta2], [v4.1.0.beta3][RubyGems-v4.1.0.beta3], [v4.1.0][RubyGems-v4.1.0], [v4.1.1][RubyGems-v4.1.1], [v4.1.2][RubyGems-v4.1.2], [v4.1.3][RubyGems-v4.1.3], [v4.1.4][RubyGems-v4.1.4]
* bundler 4.1.4
  * 4.0.3 to [v4.0.4][bundler-v4.0.4], [v4.0.5][bundler-v4.0.5], [v4.0.6][bundler-v4.0.6], [v4.0.7][bundler-v4.0.7], [v4.0.8][bundler-v4.0.8], [v4.0.9][bundler-v4.0.9], [v4.0.10][bundler-v4.0.10], [v4.0.11][bundler-v4.0.11], [v4.0.12][bundler-v4.0.12], [v4.0.13][bundler-v4.0.13], [v4.0.14][bundler-v4.0.14], [v4.0.15][bundler-v4.0.15], [v4.0.16][bundler-v4.0.16], [v4.0.17][bundler-v4.0.17], [v4.0.18][bundler-v4.0.18], [v4.0.19][bundler-v4.0.19], [v4.0.20][bundler-v4.0.20], [v4.0.21][bundler-v4.0.21], [v4.0.22][bundler-v4.0.22], [v4.0.23][bundler-v4.0.23], [v4.0.24][bundler-v4.0.24], [v4.0.25][bundler-v4.0.25], [v4.0.26][bundler-v4.0.26], [v4.1.0.beta1][bundler-v4.1.0.beta1], [v4.1.0.beta2][bundler-v4.1.0.beta2], [v4.1.0.beta3][bundler-v4.1.0.beta3], [v4.1.0][bundler-v4.1.0], [v4.1.1][bundler-v4.1.1], [v4.1.2][bundler-v4.1.2], [v4.1.3][bundler-v4.1.3], [v4.1.4][bundler-v4.1.4]
* date 3.7.1
  * 3.5.1 to [v3.6.0][date-v3.6.0], [v3.7.0][date-v3.7.0], [v3.7.1][date-v3.7.1]
* delegate 0.7.0
  * 0.6.1 to [v0.7.0][delegate-v0.7.0]
* digest 3.3.1
  * 3.2.1 to [v3.3.0][digest-v3.3.0], [v3.3.1][digest-v3.3.1]
* erb 6.1.0
  * 6.0.1 to [v6.0.1.1][erb-v6.0.1.1], [v6.0.2][erb-v6.0.2], [v6.0.3][erb-v6.0.3], [v6.0.4][erb-v6.0.4], [v6.0.5][erb-v6.0.5], [v6.0.6][erb-v6.0.6], [v6.0.7][erb-v6.0.7], [v6.1.0][erb-v6.1.0]
* error_highlight 0.7.4
* etc 1.5.1
  * 1.4.6 to [v1.5.0][etc-v1.5.0], [v1.5.1][etc-v1.5.1]
* fileutils 1.8.2
  * 1.8.0 to [v1.8.1][fileutils-v1.8.1], [v1.8.2][fileutils-v1.8.2]
* io-console 0.9.6
  * 0.8.2 to [v0.9.0][io-console-v0.9.0], [v0.9.1][io-console-v0.9.1], [v0.9.2][io-console-v0.9.2], [v0.9.3][io-console-v0.9.3], [v0.9.4][io-console-v0.9.4], [v0.9.5][io-console-v0.9.5], [v0.9.6][io-console-v0.9.6]
* io-wait 999.999.999
* ipaddr 1.3.2
  * 1.2.8 to [v1.2.9][ipaddr-v1.2.9], [v1.3.0][ipaddr-v1.3.0], [v1.3.1][ipaddr-v1.3.1], [v1.3.2][ipaddr-v1.3.2]
* json 3.3.2
  * 2.18.0 to [v2.18.1][json-v2.18.1], [v2.18.2][json-v2.18.2], [v2.18.3][json-v2.18.3], [v2.18.4][json-v2.18.4], [v2.18.5][json-v2.18.5], [v2.19.0][json-v2.19.0], [v2.19.1][json-v2.19.1], [v2.19.2][json-v2.19.2], [v2.19.3][json-v2.19.3], [v2.19.4][json-v2.19.4], [v2.19.5][json-v2.19.5], [v2.19.6][json-v2.19.6], [v2.19.7][json-v2.19.7], [v2.19.8][json-v2.19.8], [v2.19.9][json-v2.19.9], [v2.20.0][json-v2.20.0], [v2.21.0][json-v2.21.0], [v2.21.2][json-v2.21.2], [v3.0.0.rc1][json-v3.0.0.rc1], [v3.0.0][json-v3.0.0], [v3.0.1][json-v3.0.1], [v3.0.2][json-v3.0.2], [v3.1.0][json-v3.1.0], [v3.2.0][json-v3.2.0], [v3.3.0][json-v3.3.0], [v3.3.1][json-v3.3.1], [v3.3.2][json-v3.3.2]
* net-http 0.11.1
  * 0.9.1 to [v0.10.0][net-http-v0.10.0], [v0.11.0][net-http-v0.11.0], [v0.11.1][net-http-v0.11.1]
* net-protocol 0.4.0
  * 0.2.2 to [v0.3.0][net-protocol-v0.3.0], [v0.4.0][net-protocol-v0.4.0]
* open3 0.3.1
  * 0.2.1 to [v0.3.0][open3-v0.3.0], [v0.3.1][open3-v0.3.1]
* openssl 4.1.0
  * 4.0.0 to [v4.0.1][openssl-v4.0.1], [v4.0.2][openssl-v4.0.2], [v4.1.0][openssl-v4.1.0]
* pp 0.6.4
  * 0.6.3 to [v0.6.4][pp-v0.6.4]
* prettyprint 0.2.1
  * 0.2.0 to [v0.2.1][prettyprint-v0.2.1]
* psych 5.5.4
  * 5.3.1 to [v5.4.0][psych-v5.4.0], [v5.5.0][psych-v5.5.0], [v5.5.1][psych-v5.5.1], [v5.5.2][psych-v5.5.2], [v5.5.3][psych-v5.5.3], [v5.5.4][psych-v5.5.4]
* resolv 0.8.3
  * 0.7.0 to [v0.7.1][resolv-v0.7.1], [v0.7.2][resolv-v0.7.2], [v0.8.0][resolv-v0.8.0], [v0.8.1][resolv-v0.8.1], [v0.8.2][resolv-v0.8.2], [v0.8.3][resolv-v0.8.3]
* shellwords 0.3.0
  * 0.2.2 to [v0.3.0][shellwords-v0.3.0]
* stringio 3.2.3
  * 3.2.0 to [v3.2.1][stringio-v3.2.1], [v3.2.2][stringio-v3.2.2], [v3.2.3][stringio-v3.2.3]
* strscan 3.2.1
  * 3.1.6 to [v3.1.7][strscan-v3.1.7], [v3.1.8][strscan-v3.1.8], [v3.1.9][strscan-v3.1.9], [v3.2.0][strscan-v3.2.0], [v3.2.1][strscan-v3.2.1]
* syntax_suggest 3.1.0
  * 2.0.2 to [v3.1.0][syntax_suggest-v3.1.0]
* tempfile 0.3.2
  * 0.3.1 to [v0.3.2][tempfile-v0.3.2]
* time 0.5.0
  * 0.4.2 to [v0.5.0][time-v0.5.0]
* timeout 0.6.1
  * 0.6.0 to [v0.6.1][timeout-v0.6.1]
* tmpdir 0.3.2
  * 0.3.1 to [v0.3.2][tmpdir-v0.3.2]
* un 0.4.0
  * 0.3.0 to [v0.4.0][un-v0.4.0]
* uri 1.1.4
  * 1.1.1 to [v1.1.2][uri-v1.1.2], [v1.1.3][uri-v1.1.3], [v1.1.4][uri-v1.1.4]
* zlib 3.3.3
  * 3.2.2 to [v3.2.3][zlib-v3.2.3], [v3.2.4][zlib-v3.2.4], [v3.3.0][zlib-v3.3.0], [v3.3.1][zlib-v3.3.1], [v3.3.2][zlib-v3.3.2], [v3.3.3][zlib-v3.3.3]

### The following bundled gems are updated.

* minitest 6.1.0
* power_assert 3.1.1
  * 3.0.1 to [v3.1.0][power_assert-v3.1.0], [v3.1.1][power_assert-v3.1.1]
* rake 13.4.2
  * 13.3.1 to [v13.4.0][rake-v13.4.0], [v13.4.1][rake-v13.4.1], [v13.4.2][rake-v13.4.2]
* test-unit 3.8.0
  * 3.7.5 to [3.7.6][test-unit-3.7.6], [3.7.7][test-unit-3.7.7], [3.7.8][test-unit-3.7.8], [3.7.9][test-unit-3.7.9], [3.8.0][test-unit-3.8.0]
* rexml 3.5.2
  * 3.4.4 to [v3.4.5][rexml-v3.4.5], [v3.4.6][rexml-v3.4.6], [v3.4.7][rexml-v3.4.7], [v3.4.8][rexml-v3.4.8], [v3.4.9][rexml-v3.4.9], [v3.5.0][rexml-v3.5.0], [v3.5.1][rexml-v3.5.1], [v3.5.2][rexml-v3.5.2]
* rss 0.3.4
  * 0.3.2 to [0.3.3][rss-0.3.3], [0.3.4][rss-0.3.4]
* net-imap 0.7.0
  * 0.6.2 to [v0.6.3][net-imap-v0.6.3], [v0.6.4][net-imap-v0.6.4], [v0.6.4.1][net-imap-v0.6.4.1], [v0.6.5][net-imap-v0.6.5], [v0.6.6][net-imap-v0.6.6], [v0.6.7][net-imap-v0.6.7], [v0.6.8][net-imap-v0.6.8], [v0.6.9][net-imap-v0.6.9], [v0.6.10][net-imap-v0.6.10], [v0.7.0][net-imap-v0.7.0]
* net-smtp 0.5.2
  * 0.5.1 to [v0.5.2][net-smtp-v0.5.2]
* rbs 4.4.0
  * 3.10.0 to [v3.10.1][rbs-v3.10.1], [v3.10.2][rbs-v3.10.2], [v3.10.3][rbs-v3.10.3], [v3.10.4][rbs-v3.10.4], [v4.0.0.dev.1][rbs-v4.0.0.dev.1], [v4.0.0.dev.2][rbs-v4.0.0.dev.2], [v4.0.0.dev.3][rbs-v4.0.0.dev.3], [v4.0.0.dev.4][rbs-v4.0.0.dev.4], [v4.0.0.dev.5][rbs-v4.0.0.dev.5], [v4.0.0][rbs-v4.0.0], [v4.0.1.dev.1][rbs-v4.0.1.dev.1], [v4.0.1.dev.2][rbs-v4.0.1.dev.2], [v4.0.1][rbs-v4.0.1], [v4.0.2][rbs-v4.0.2], [v4.0.3][rbs-v4.0.3], [v4.1.0.pre.1][rbs-v4.1.0.pre.1], [v4.1.0.pre.2][rbs-v4.1.0.pre.2], [v4.1.0][rbs-v4.1.0], [v4.1.1.pre.1][rbs-v4.1.1.pre.1], [v4.1.1][rbs-v4.1.1], [v4.1.2][rbs-v4.1.2], [v4.1.3][rbs-v4.1.3], [v4.2.0.pre.1][rbs-v4.2.0.pre.1], [v4.2.0][rbs-v4.2.0], [v4.2.1.pre.1][rbs-v4.2.1.pre.1], [v4.3.0.pre.1][rbs-v4.3.0.pre.1], [v4.3.0.pre.2][rbs-v4.3.0.pre.2], [v4.3.0][rbs-v4.3.0], [v4.4.0.pre.1][rbs-v4.4.0.pre.1], [v4.4.0.pre.2][rbs-v4.4.0.pre.2], [v4.4.0.pre.3][rbs-v4.4.0.pre.3], [v4.4.0][rbs-v4.4.0]
* typeprof 0.33.3
* debug 1.13.3
  * 1.11.1 to [v1.11.2][debug-v1.11.2], [v1.12.0][debug-v1.12.0], [v1.13.0][debug-v1.13.0], [v1.13.1][debug-v1.13.1], [v1.13.2][debug-v1.13.2], [v1.13.3][debug-v1.13.3]
* mutex_m 0.3.0
* bigdecimal 4.1.4
  * 4.0.1 to [v4.1.0][bigdecimal-v4.1.0], [v4.1.1][bigdecimal-v4.1.1], [v4.1.2][bigdecimal-v4.1.2], [v4.1.3][bigdecimal-v4.1.3], [v4.1.4][bigdecimal-v4.1.4]
* resolv-replace 0.2.0
  * 0.1.1 to [v0.2.0][resolv-replace-v0.2.0]
* rinda 0.2.1
  * 0.2.0 to [v0.2.1][rinda-v0.2.1]
* drb 2.3.2
  * 2.2.3 to [v2.3.0][drb-v2.3.0], [v2.3.1][drb-v2.3.1], [v2.3.2][drb-v2.3.2]
* nkf 0.3.0
  * 0.2.0 to [v0.3.0][nkf-v0.3.0]
* syslog 0.4.0
  * 0.3.0 to [v0.4.0][syslog-v0.4.0]
* csv 3.4.0
  * 3.3.5 to [v3.3.6][csv-v3.3.6], [v3.3.7][csv-v3.3.7], [v3.3.8][csv-v3.3.8], [v3.3.9][csv-v3.3.9]
* repl_type_completor 0.1.18
  * 0.1.12 to [v0.1.13][repl_type_completor-v0.1.13], [v0.1.14][repl_type_completor-v0.1.14], [v0.1.15][repl_type_completor-v0.1.15], [v0.1.16][repl_type_completor-v0.1.16], [v0.1.17][repl_type_completor-v0.1.17]
* pstore 0.3.0
  * 0.2.0 to [v0.2.1][pstore-v0.2.1], [v0.3.0][pstore-v0.3.0]
* rdoc 8.2.0
  * 7.0.3 to [v7.0.4][rdoc-v7.0.4], [v7.1.0][rdoc-v7.1.0], [v7.2.0][rdoc-v7.2.0], [v8.0.0][rdoc-v8.0.0], [v8.1.0][rdoc-v8.1.0], [v8.2.0][rdoc-v8.2.0]
* win32ole 1.9.3
  * 1.9.2 to [v1.9.3][win32ole-v1.9.3]
* irb 1.19.0
  * 1.16.0 to [v1.17.0][irb-v1.17.0], [v1.18.0][irb-v1.18.0], [v1.19.0][irb-v1.19.0]
* reline 0.8.0
  * 0.6.3 to [v0.7.0][reline-v0.7.0], [v0.8.0][reline-v0.8.0]
* fiddle 1.1.9
  * 1.1.8 to [v1.1.9][fiddle-v1.1.9]

### RubyGems and Bundler

Ruby 4.1 bundles RubyGems and Bundler version 4.1. See the following links for details.

* [What's New in RubyGems/Bundler 4.1 - RubyGems Blog](https://blog.rubygems.org/2026/11/16/whats-new-rubygems-bundler-4-1.html)
* [4.1.0 Released - RubyGems Blog](https://blog.rubygems.org/2026/11/16/4.1.0-released.html)
* [4.1.1 Released - RubyGems Blog](https://blog.rubygems.org/2026/11/25/4.1.1-released.html)

## Supported platforms

* Support code for the following platforms has been removed.  Their
  vendors or distributors have ended support, there is no environment to
  test Ruby on them, and none of them has a platform maintainer.
  [[GH-19010]] [[GH-19185]]

    * AmigaOS
    * AtheOS
    * BSD/OS (BSDi)
    * ESIX
    * EWS-UX (NEC EWS4800)
    * FreeBSD, NetBSD and OpenBSD with a.out binaries
    * GNU/kFreeBSD
    * GNU/kOpenSolaris
    * HI-UX/MPP
    * HP-UX on the HP 9000 Series 300
    * Interix (Windows Services for UNIX)
    * IRIX
    * MirOS BSD
    * NeXTSTEP, OpenStep and Rhapsody
    * OSF/1 (Tru64 UNIX)
    * QNX Neutrino
    * SunOS 4 (Solaris, i.e. SunOS 5, is unaffected)
    * System V Release 4
    * UNICOS/mp (Cray X1)
    * UX/PDS

* Support code for the following old versions has been removed. [[GH-19185]]

    * Cygwin 1.3 and earlier
    * Solaris 9 and earlier
    * Linux 2.6.23 and earlier (RHEL 5)

* Windows 10 1703 or later no longer needs the `LongPathsEnabled` registry
  value to use paths longer than 260 characters.  This applies to any process
  running the interpreter, including a program which embeds libruby.  Each path
  component is still limited to 255 characters, and a child process still
  starts with the `MAX_PATH` limited current directory. [[Bug #18947]]

* On 64-bit Windows with MSVC (mswin), String, Array and MatchData can now be
  2GiB or longer.  Their lengths used to be `long`, which is 32 bits there.
  [[Feature #22400]]

* Building Ruby with MSVC now requires Visual Studio 2017 version 15.8
  (`_MSC_VER` 1915) or later. [[GH-19014]]

* Ruby built with MSVC now requires Windows 10 version 1809 (build 17763)
  or Windows Server 2019 or later.  Earlier Windows 10 releases and Windows
  Server 2016 are no longer supported. [[GH-19056]]

* Ruby built with MSVC for arm64 Windows is now built and tested in CI,
  including `nmake check`.  [[Feature #21277]]

* Ruby can now be built for mswin with clang-cl by
  `win32\configure.bat CC=clang-cl`.  This requires clang-cl 15 or later
  (Visual Studio 2022 version 17.4 or later), and the installed ruby builds
  C extensions with clang-cl too.  [[GH-19333]]

* `win32\configure.bat --with-gnu-make` writes `GNUmakefile` so that mswin
  can be built with GNU make in parallel.  This is experimental, and `nmake`
  stays the default.  The installed ruby builds C extensions with `make`
  found in `PATH`, which `make install` does not install.  [[Feature #22408]]

* `win32\configure.bat --with-mimalloc` makes the GC allocate memory with
  mimalloc from vcpkg.  Only `ruby_xmalloc` and its family use mimalloc, so
  a C extension that frees their memory with `free`, or memory from `malloc`
  with `ruby_xfree`, crashes.  [[Feature #22503]]

* Ruby on macOS now requires Mac OS X 10.6 or later.  Mac OS X 10.5 and
  PowerPC Macs are no longer supported.  [[Feature #22402]]

## Compatibility issues

* More void value expressions are rejected as a SyntaxError, such as
  `x = begin; return; 1; end` and a `case` whose branches all `return`.
  [[Bug #21669]]

* Ractor

    * A class or module can now be modified only by the Ractor which created
      it, its *owner*.  Defining, removing or undefining methods, `alias`,
      changing visibility, `include`/`prepend`, `Module#refine`, defining or
      removing constants, registering an `autoload`, writing the class's own
      instance variables and class variables, `Module#freeze` and
      `Module#set_temporary_name` raise `Ractor::IsolationError` in any other
      Ractor. Reading is unchanged. Everything defined at boot or by the main
      Ractor, `require`d libraries included, is owned by the main Ractor, so a
      non-main Ractor can no longer monkey-patch it. Since defining a constant
      in a foreign class is prohibited, it can not define a top-level class or
      module name either. In exchange, a Ractor has full use of the classes it
      creates itself, including unshareable constants, instance variables and
      class variable values, which not even the main Ractor could do before.
      See doc/language/ractor.md. [[Feature #22226]]

    * `Kernel#at_exit` and `END {}` now raise `Ractor::IsolationError` when
      called in a non-main Ractor. Previously the registered handler ran in
      the main Ractor at process exit, which was confusing. [[Feature #22139]]

    * `Ractor.make_shareable` now raises `Ractor::Error` for an `IO` object,
      and `Ractor.shareable?` returns `false` for it. A frozen `IO` used to be
      shareable, but almost all of its methods raise `FrozenError` and it can
      still refer to unshareable objects through the members of `rb_io_t`.
      [[GH-18174]]

    * `Ractor.new` and `Ractor.shareable_proc` raise `Ractor::IsolationError`
      instead of `ArgumentError` for an unshareable outer variable.
      [[Bug #21551]]

    * A new Ractor no longer inherits the fiber storage and the
      `Thread.handle_interrupt` state of the creating thread.
      [[GH-17639]] [[GH-17640]]

    * `Ractor.new(&method(:foo))` raises `Ractor::IsolationError` unless the
      receiver of the Method is shareable. It used to run the method without
      checking the receiver.  [[Feature #22444]] [[Bug #22507]]

    * `Ractor.select` raises `Ractor::ClosedError` if any of the ports is
      closed and has no more messages.  [[GH-19947]]

    * Copying a class or module owned by another Ractor raises
      `Ractor::IsolationError`.  [[GH-19491]]

* GC tuning environment variables were renamed.
  `RUBY_GC_HEAP_INIT_SLOTS` and `RUBY_GC_HEAP_<n>_INIT_SLOTS` are replaced by
  `RUBY_GC_HEAP_INIT_BYTES`, and `RUBY_GC_HEAP_GROWTH_MAX_SLOTS` by
  `RUBY_GC_HEAP_GROWTH_MAX_BYTES`.  The old names are ignored.
  [[GH-15738]] [[GH-16508]]

* `Random.urandom` now raises `RangeError` for every size too large for a
  String, as `Random#bytes` does.  A size that still fit in an `unsigned long`
  used to raise `ArgumentError`. [[Feature #22400]]

* `Struct#[]` and `Struct#[]=` now raise `IndexError` for every out-of-range
  Integer index within the range of Array indices.  An index past the `int`
  range used to raise `RangeError`. [[Feature #22400]]

* On Windows, a script read from stdin, as in `ruby < script.rb`, now
  defaults to UTF-8 as a script file does.  It used to default to the
  locale encoding, such as Windows-31J on a CP932 console. [[GH-17514]]

* `File::Stat#dev` and `File::Stat#rdev` on Windows now hold the volume
  serial number instead of the drive letter index, so two paths to one file
  through `subst` or a UNC share get the same `dev` and `ino`, and
  `File#stat` agrees with `File.stat`. [[Feature #14177]]

* `Class.allocate` now raises `TypeError`.  `Class#initialize` was removed,
  and `Class.new` is now a singleton method of `Class`.  [[Feature #22376]]

* `String#crypt` now raises `NotImplementedError` if crypt(3) is not defined.

## Stdlib compatibility issues

* prism is now a bundled gem.  Under Bundler, `require "prism"` needs prism
  in the Gemfile.  Use `Ruby::Prism` for the parser of the running
  interpreter.  [[Feature #22379]]

* tsort and win32-registry are now bundled gems.  Under Bundler, add them to
  the Gemfile to `require` them.  [[Feature #21442]] [[Bug #21855]]

* Coverage

    * The arrays used as keys in the branch and method coverage results are
      now frozen.  [[Bug #22250]]

* `Etc.getlogin` on Windows now returns the login name determined when the
  process starts, from the `USER` or `USERNAME` environment variable or
  `GetUserName()`.  It used to follow later changes to `ENV['USER']`.
  [[GH-18623]]

* `Etc.uname` on Windows now reports the actual Windows version.  It used
  to report 6.2.9200 on Windows 8.1 and later.  Its `:machine` is now
  `"ARM64"` on arm64 Windows instead of `"unknown"`.
  [[GH-19015]] [[GH-19074]]

* `Etc.nprocessors` on Windows now counts the logical processors of all
  processor groups.  It used to return at most 64. [[GH-19070]]

* Net::HTTP

    * `require "net/http"` no longer loads resolv.  Code that uses `Resolv`
      has to `require "resolv"` itself. [[GH-net-http #355]]

* ObjectSpace

    * `ObjectSpace.count_nodes` was removed. [[GH-15766]]

* Resolv

    * On Windows other than Cygwin, the default configuration now comes from
      the registry even when `/etc/resolv.conf` exists.  That path resolves
      against the current drive there, so a stray `etc\resolv.conf` at the
      drive root used to shadow the DNS settings of the system.
      [[GH-resolv #153]]

* Socket

    * `Socket.gethostbyname`, `Socket.gethostbyaddr` and
      `TCPSocket.gethostbyname` were removed.  [[Feature #17944]]

    * `Addrinfo#to_s` is deprecated.  Use `Addrinfo#to_sockaddr` instead.
      [[GH-19879]]

    * `TCPSocket.new` now connects through Happy Eyeballs Version 2 on
      Windows as well, so a host that answers with both an IPv6 and an IPv4
      address no longer waits for the IPv6 attempt to time out. When it
      resolves the IPv6 and IPv4 addresses in parallel, the hostname
      resolution, which used to ignore `resolv_timeout` and `open_timeout`
      there, now raises `IO::TimeoutError` once the timeout expires.
      [[GH-18791]] [[GH-19921]]

    * On Windows, a connection that is refused or unreachable now raises the
      matching `Errno` class as soon as Winsock reports it, instead of
      `Errno::ETIMEDOUT` once the whole `connect_timeout` has passed. Code
      rescuing `Errno::ETIMEDOUT` there has to rescue the real error instead.
      [[Bug #18661]]

    * On Windows, `BasicSocket#getsockopt(:SOCKET, :ERROR)` now reports an
      errno as it does on the other platforms, instead of the raw WinSock
      error code. Code comparing it with a `WSAE*` value has to compare it
      with the matching `Errno::*::Errno` instead. [[Bug #18661]]

## C API updates

* `RB_NOGVL_PENDING_INTR_FAIL` is added as a flag for `rb_nogvl`.
  `rb_nogvl` does not enter the blocking region (and does not call the
  given function), returning `0`, if the current thread has pending
  interrupts, including interrupts masked by `Thread.handle_interrupt`.
  As with the existing skip path, `errno` is `0` because the function was
  never called.  [[Feature #22138]]

* `rb_internal_thread_add_event_hook` now works on Windows.  It used to be a
  no-op there, so a profiler built on the thread event hooks recorded nothing.
  [[Feature #18339]]

* The following APIs are added.

    * `RUBY_TYPED_THREAD_SAFE_FREE` [[Feature #22067]]
    * `rb_iseq_load_from_binary` [[Feature #22222]]
    * `rb_process_status_for` [[Feature #21704]]
    * `rb_mod_descendants` [[Feature #9779]]
    * `rb_int_parse_cstr` and `RB_INT_PARSE_*` [[GH-16322]]
    * `rb_str_no_gvl_safe_acquire` and `rb_str_no_gvl_safe_release`
      [[GH-19097]]
    * `rb_gc_update_moved` [[GH-18634]]
    * `rb_io_buffer_advance`, `rb_io_buffer_new_locked` and other
      `IO::Buffer` functions, and `RUBY_IO_BUFFER_MAP_ALIGNMENT`
      [[Feature #21700]] [[GH-18429]] [[GH-19122]]

* `rb_io_buffer_read`, `rb_io_buffer_pread`, `rb_io_buffer_write`,
  `rb_io_buffer_pwrite` and the corresponding `rb_fiber_scheduler_io_*`
  functions now take `(offset, length)` instead of `(length, offset)`.
  `length` is now the maximum number of bytes to transfer in a single
  operation, rather than the minimum, so callers must handle short
  transfers. Existing code still compiles, but must be updated. Use
  `RUBY_IO_BUFFER_VERSION >= 3` to support both.  [[GH-18483]]

* The following APIs are deprecated.

    * `RHASH_TBL` [[Feature #22232]]
    * `struct RData`; use the `TypedData` API instead [[Feature #21768]]
    * `rb_class_path_cached`; use `rb_mod_name` [[GH-17014]]
    * `rb_freeze_singleton_class` [[GH-18922]]

### Embedded TypedData

* The `RUBY_TYPED_EMBEDDABLE` flag is now public and documented and can be used by C extensions.
  It allows allocating C structs directly into Ruby object slots, which reduces pointer chasing,
  and in some case memory usage.
  See the C extension documentation for details. [[Feature #21853]]

* Added new C23 inspired allocator functions, that takes the previous memory size.
  This allow the Ruby GC to better keep track of memory usage, improving its heuristics.
  It also improves the performance of system allocators that support C23 `free_sized`.

  However, it is important to note that passing an incorrect size to these function is undefined
  behavior and may result in crashes or memory leaks.

  - `ruby_xfree_sized(void *ptr, size_t size)`
  - `ruby_xrealloc_sized(void *ptr, size_t newsiz, size_t oldsiz)`
  - `ruby_xrealloc2_sized(void *ptr, size_t newelems, size_t newsiz, size_t oldelems)`

  [[Feature #21861]]

### Float parsing and formatting

* Functions to parse and format floats without going through Ruby objects
  are added. [[Feature #22744]]

  - `ruby_scan_float(const char *str, ssize_t len, size_t *retlen)` parses a
    decimal number from a buffer that doesn't need to be NUL terminated,
    like `ruby_scan_digits()` does for integers.
  - `ruby_format_float(double value, char *buf, size_t size)` writes the
    `Float#to_s` representation into a buffer of `RUBY_FLOAT_FORMAT_MAXLEN`
    bytes, without a terminating NUL.

### Ractor-scoped GC address registration

* `rb_gc_register_address` and `rb_global_variable` now register the address
  with the calling Ractor, and only that Ractor's GC marks the stored object.

  Any Ractor may register an address, but the value stored through it must be a
  special constant, a shareable object, or an unshareable object owned by the
  registering Ractor. Storing another Ractor's unshareable object can result in
  the object being freed while the address still refers to it (use-after-free).

  If the address has process lifetime (a static VALUE), register it from the
  main Ractor or keep the stored values shareable.

  When the registering Ractor is joined with `Ractor#value`, remaining
  registrations move to the joining Ractor; otherwise they move to the main
  Ractor once the dead Ractor is collected.

  [[Feature #22277]]

### Type for lengths and indices

* `rb_len_t` and `rb_ulen_t` are added as the types of the lengths and indices
  of String, Array and MatchData, with `LEN2NUM`, `NUM2LEN`, `ULEN2NUM`,
  `NUM2ULEN`, `FIX2LEN`, `LEN2FIX`, `FIX2ULEN`, `rb_len2int`, `PRIdLEN` and
  its siblings, `RB_LEN_MAX`, `RB_LEN_MIN`, `RB_ULEN_MAX`, `SIZEOF_RB_LEN_T`
  and `HAVE_RB_LEN_T`.
  `RbConfig::SIZEOF["rb_len_t"]` gives its size to an extconf.rb.  They are
  `long`, except on 64-bit mswin, where they are 64 bits.  The C API that
  carries such lengths, such as `RSTRING_LEN` and `rb_range_beg_len`, uses
  them.
  [[Feature #22400]]

* On 64-bit mswin this changes the ABI, so extensions have to be rebuilt.  An
  extension that passes a `long *` to an output parameter such as
  `rb_range_beg_len` no longer compiles there, and one that keeps a length in
  `long` truncates it at 2GiB.  Keep such lengths in `rb_len_t`, or convert
  them with `rb_len2long`.  An extension that also supports older versions can
  check `HAVE_RB_LEN_T` and fall back to `typedef long rb_len_t`.
  [[Feature #22400]]

* On mswin, extensions are now built with incompatible pointer types
  (warning C4133) as errors.  Besides a `long *` passed where an
  `rb_len_t *` is expected, this rejects any other mismatched pointer that
  used to compile with a warning.
  [[Feature #22400]]

* `rb_len2long` is added to convert an `rb_len_t` to `long`, raising
  `RangeError` via the new `rb_out_of_long` when it does not fit, for
  extensions that keep a length in `long`. [[Feature #22400]]

### Atomic operations

* `RUBY_ATOMIC_SIZE_LOAD` is added as the `size_t` counterpart of
  `RUBY_ATOMIC_LOAD`, alongside the existing `RUBY_ATOMIC_SIZE_ADD`,
  `RUBY_ATOMIC_SIZE_SUB`, `RUBY_ATOMIC_SIZE_CAS` and `RUBY_ATOMIC_SIZE_EXCHANGE`.
  [[GH-19476]]

### Removed APIs

The following APIs, which have been deprecated for many years, are removed.
[[Feature #21768]]

* old postponed job functions,
* untyped data object type/functions,
* old APIs to allocate a data object,
* taintedness/trustedness enums/macros,
* `rb_gc_force_recycle` function,
* `rb_iterate` function,
* `rb_clear_constant_cache` function,
* `rb_complex_polar` function (use `rb_complex_new_polar`),
* `rb_clone_setup` and `rb_dup_setup` functions, and `CLONESETUP` and
  `DUPSETUP` macros,
* `RUBY_FL_DUPPED` flag,
* `RSTRUCT_PTR` macro,
* `rb_mul_size_overflow` function,
* and some functions and constants for internal use.

Additionally, `ruby/missing.h` no longer declares `crypt` if crypt(3) is
not defined.

## Implementation improvements

- The default garbage collector has been switched from a freelist allocator to a bump pointer allocator. [[GH-17201]]

- The error_highlight, did_you_mean, and syntax_suggest gems are now
  loaded lazily on the first error display instead of at interpreter
  boot, which reduces startup time.  `Process.warmup` loads them
  eagerly so that pre-forking servers keep their code in
  copy-on-write shared memory.  [[Feature #21951]]

- On Windows, timed waits such as `sleep` use high-resolution waitable
  timers.  `sleep(0.001)` used to take 15.6 ms on average, and now takes
  about 1.5 ms, without raising the timer resolution of the whole process.
  [[GH-19059]]

### Ractor

A lot of work has gone into making Ractors more stable, performant, and usable. These improvements bring the Ractor implementation closer to leaving experimental status.

* The default GC now runs **per Ractor**: each Ractor collects its own heap
  on its own thread without stopping the others. A stop-the-world
  collection only runs when it is really needed (explicit full `GC.start`,
  shareable-object growth, reclaiming dead Ractors' heaps). Allocation-heavy
  Ractor programs now scale like forked processes. [[Feature #22227]]

* `RUBY_GC_RACTOR_HEAP_INIT_BYTES` is added to configure the initial size
  of each heap of a non-main Ractor. It is the counterpart of
  `RUBY_GC_HEAP_INIT_BYTES`, which now applies to the main Ractor only, and
  accepts the same `k`, `m` and `g` suffixes. [[GH-18806]]

  The value is also a floor for the life of the Ractor: a heap below it
  grows without running a GC, and the GC keeps that much free space for
  reuse instead of releasing it.
  The default is 256KB, a tenth of the main Ractor's. This keeps Ractors
  cheap to create and suits programs that run many of them, but a Ractor
  that allocates a lot runs GCs more often throughout its life.

  Programs with few, long-lived Ractors should raise the value. For
  example, a server that keeps a pool of Ractors and handles one request
  per Ractor may want something like `RUBY_GC_RACTOR_HEAP_INIT_BYTES=4M`.
  The cost is memory: the size applies to every heap of every non-main
  Ractor.

* `GC.start(global: false)` can be used when multiple Ractors are running to force
   a Ractor-local GC. By default, `GC.start` runs a global GC (all Ractors) like
   before. This can also be triggered with `GC.start(global: true)`. The `global`
   keyword argument has no effect when a single Ractor is running.
   [[GH-18364]]

  Visible behavior changes:

  * `Ractor#value` returns the value only once. A second call raises
    `Ractor::Error`.
  * `GC.disable` in any Ractor stops automatic GC in all Ractors until
    every Ractor that called it has called `GC.enable`. One Ractor's
    `GC.enable` no longer overrides another Ractor's `GC.disable`.
  * `ObjectSpace.each_object` enumerates the calling Ractor's own objects
    plus other Ractors' shareable objects (`ObjectSpace.dump_all` still
    covers everything).
  * `ObjectSpace.define_finalizer` on another Ractor's object raises
    `Ractor::IsolationError`.

* `Ractor#monitor` now sends an Array naming the Ractor and what happened to
  it, `[ractor, :exited]` or `[ractor, :aborted]`, where it used to send the
  bare Symbol `:exited` or `:aborted`.  Several Ractors can then report to one
  port and the receiver still knows which one finished. The Array is built for
  the receiving Ractor, so watching many Ractors leaves no shareable objects
  behind. [[GH-18805]]

      r = Ractor.new { :ok }
      r.monitor(port = Ractor::Port.new)
      port.receive #=> [r, :exited]

  One port can therefore watch a whole group, which is all a supervisor
  needs:

      workers.each { |r| r.monitor port }

      until workers.empty?
        r, status = port.receive
        workers.delete(r)
        workers << restart(r) if status == :aborted
      end

* `Ractor.new` no longer prints the "Ractor API is experimental" warning.
  The Ractor API is still experimental and may change in future versions.
  [[Feature #22732]]

### M:N thread scheduler

* The scheduler scales with the number of waiters and of Ractors, where it
  used to walk a list or take one lock for all of them:

  * A timed wait sits in a hierarchical timer wheel rather than on a list
    sorted by deadline, which was inserted into by a linear scan. [[GH-18339]]
  * An fd stays armed in the backend between waits, instead of being added
    before each wait and removed after each wake. [[GH-18566]]
  * The io-wait bookkeeping is sharded by fd, rather than serialized on one
    lock across every fd. [[GH-18458]]
  * A timed wait on an fd rides the scheduler instead of going to a blocking
    region, which cost a native thread handoff per wait. [[GH-18328]]
  * A context switch, and leaving or rejoining the shared pool, no longer take
    the scheduler's global lock. [[GH-18445]] [[GH-18453]]

* The `RUBY_MN_THREADS` environment variable now runs from no M:N scheduling
  at all to all of it.  `-1` is new: a Ractor's threads have been M:N since
  the scheduler was added, with no way to turn that off.  `0` and `1` are
  unchanged. [[GH-18652]]

  | | main thread | the main Ractor's other threads | a Ractor's threads |
  |---|---|---|---|
  | `-1` | 1:1 | 1:1 | 1:1 |
  | `0` or unset | 1:1 | 1:1 | M:N |
  | `1` | 1:1 | M:N | M:N |
  | `2` | M:N | M:N | M:N |

* `RUBY_MN_THREADS=2` is new.  The main thread is resumed like any other M:N
  thread rather than woken on a native thread of its own, which costs an order
  of magnitude more.  It pays off when the main thread drives the work, and
  does nothing for one that only starts other threads and waits. [[GH-18652]]

  The main thread is then no longer bound to one OS thread, which is what the
  M:N scheduler already meant for every other thread:

  * A C extension that keeps state per OS thread has to call
    `rb_thread_lock_native_thread()`.
  * What must run on the process's initial thread does not work at all,
    pinning included: macOS AppKit and CFRunLoop, and hosts that embed Ruby
    and return into their own main loop.

* The OS thread name is no longer set from the Ruby thread for M:N threads:
  one native thread runs many of them over its life.  `Thread#name=` was
  already skipped for the same reason. [[GH-18652]]

## JIT

### ZJIT

* Status
    * ZJIT is now ready for production use, and it is faster than YJIT on many
      benchmarks. YJIT can still be faster on some workloads, especially larger
      applications. We encourage YJIT users to try ZJIT and keep whichever is
      faster for their application.
* Major optimizations
    * Method inlining: small Ruby methods, including methods that yield to
      a block, are inlined into their callers, so that the optimizer can see
      across method boundaries. [[GH-16966]]
    * Block inlining: blocks are also inlined into the methods that yield to
      them, e.g. `Array#each`, including blocks that use `break` or `return`.
      [[GH-20137]] [[GH-20197]] [[GH-20687]]
    * Lightweight frames: method calls in JIT code no longer write a full
      VM control frame. Frame metadata used by backtraces and GC is
      materialized only when needed. [[GH-16262]]
    * Optimization pass: a new linear scan register allocator, load-store
      optimization, more constant folding, and redundant guard elimination.
      [[GH-16228]] [[GH-16295]]
    * GC fastpath: allocation of objects is inlined into JIT code, skipping
      a call into the GC on the fast path. [[GH-17277]] [[GH-17759]]
* More Ruby code is compiled
    * Calls with blocks or `&block` arguments, `super`, splats, keyword
      arguments, `...` forwarding, and post-required parameters.
    * Specialized code for many core methods, e.g. `Float` arithmetic,
      `Array#[]`, `Array#length`, `Array#empty?`, `Integer#[]`,
      `String#byteslice`, `String#to_sym`, `Class#allocate`, and `new` on
      `Struct` classes.
    * Instance variable reads and shareable constants are now compiled
      while multiple Ractors are running. [[GH-18362]] [[GH-18881]]
* Command-line options
    * `--zjit-stats=FILE` writes stats as JSON when `FILE` ends with `.json`.
      [[GH-18228]]
* Ruby API
    * Add `RubyVM::ZJIT.max_compile_time_ns`,
      `RubyVM::ZJIT.max_compile_time_ns=` and
      `RubyVM::ZJIT.total_compile_time_ns` to give ZJIT a compilation time
      budget, like the YJIT methods below. [[Feature #22236]]
    * `RubyVM::ZJIT.exit_locations` and `RubyVM::ZJIT.dump_exit_locations`
      are removed along with the Stackprof output of `--zjit-trace-exits`.
      [[GH-16470]]

### YJIT

* YJIT now supports Windows (mswin) on x64 and arm64 CPUs.  Configure with
  `win32\configure.bat --enable-yjit`, which requires `rustc` with the
  `x86_64-pc-windows-msvc` or `aarch64-pc-windows-msvc` target.  Only the
  release build is supported, and MinGW is not.  [[Feature #18439]]
* Add `RubyVM::YJIT.max_compile_time_ns` and `RubyVM::YJIT.max_compile_time_ns=`
  to give YJIT a compilation time budget. When `RubyVM::YJIT.total_compile_time_ns`
  exceeds it, YJIT pauses compilation until the budget is raised, which
  spreads the warmup overhead over a longer period. [[Feature #22236]]

## Miscellaneous changes

* New environment variables: `RUBY_SHARED_FIBER_POOL_MINIMUM_COUNT`,
  `RUBY_SHARED_FIBER_POOL_MAXIMUM_COUNT` and `RUBY_SHAPE_REDBLACK_CACHE`
  [[Feature #22466]].

* The default of `RUBY_MAX_CPU` is now the number of CPUs instead of 8.
  [[GH-17100]]

* Official binary packages of Ruby built with MSVC (mswin) are published
  for x64 and arm64 at https://cache.ruby-lang.org/pub/ruby/binaries/mswin64/,
  along with daily builds of master.  They are listed in
  https://cache.ruby-lang.org/pub/ruby/binaries/index.json.  See
  doc/distribution/windows.md for their layout and names.  [[Misc #22180]]

[Bug #18661]: https://bugs.ruby-lang.org/issues/18661
[Bug #18947]: https://bugs.ruby-lang.org/issues/18947
[Bug #21551]: https://bugs.ruby-lang.org/issues/21551
[Bug #21669]: https://bugs.ruby-lang.org/issues/21669
[Bug #21855]: https://bugs.ruby-lang.org/issues/21855
[Bug #21994]: https://bugs.ruby-lang.org/issues/21994
[Bug #22250]: https://bugs.ruby-lang.org/issues/22250
[Bug #22273]: https://bugs.ruby-lang.org/issues/22273
[Bug #22276]: https://bugs.ruby-lang.org/issues/22276
[Bug #22507]: https://bugs.ruby-lang.org/issues/22507
[Bug #22545]: https://bugs.ruby-lang.org/issues/22545
[Bug #22562]: https://bugs.ruby-lang.org/issues/22562
[Feature #8948]: https://bugs.ruby-lang.org/issues/8948
[Feature #9779]: https://bugs.ruby-lang.org/issues/9779
[Feature #14177]: https://bugs.ruby-lang.org/issues/14177
[Feature #15330]: https://bugs.ruby-lang.org/issues/15330
[Feature #17056]: https://bugs.ruby-lang.org/issues/17056
[Feature #17548]: https://bugs.ruby-lang.org/issues/17548
[Feature #17593]: https://bugs.ruby-lang.org/issues/17593
[Feature #17944]: https://bugs.ruby-lang.org/issues/17944
[Feature #18339]: https://bugs.ruby-lang.org/issues/18339
[Feature #18439]: https://bugs.ruby-lang.org/issues/18439
[Feature #18915]: https://bugs.ruby-lang.org/issues/18915
[Feature #19107]: https://bugs.ruby-lang.org/issues/19107
[Feature #19333]: https://bugs.ruby-lang.org/issues/19333
[Feature #19979]: https://bugs.ruby-lang.org/issues/19979
[Feature #20163]: https://bugs.ruby-lang.org/issues/20163
[Feature #21084]: https://bugs.ruby-lang.org/issues/21084
[Feature #21277]: https://bugs.ruby-lang.org/issues/21277
[Feature #21390]: https://bugs.ruby-lang.org/issues/21390
[Feature #21442]: https://bugs.ruby-lang.org/issues/21442
[Feature #21520]: https://bugs.ruby-lang.org/issues/21520
[Feature #21700]: https://bugs.ruby-lang.org/issues/21700
[Feature #21704]: https://bugs.ruby-lang.org/issues/21704
[Feature #21768]: https://bugs.ruby-lang.org/issues/21768
[Feature #21781]: https://bugs.ruby-lang.org/issues/21781
[Feature #21785]: https://bugs.ruby-lang.org/issues/21785
[Feature #21788]: https://bugs.ruby-lang.org/issues/21788
[Feature #21795]: https://bugs.ruby-lang.org/issues/21795
[Feature #21796]: https://bugs.ruby-lang.org/issues/21796
[Feature #21800]: https://bugs.ruby-lang.org/issues/21800
[Feature #21835]: https://bugs.ruby-lang.org/issues/21835
[Feature #21853]: https://bugs.ruby-lang.org/issues/21853
[Feature #21861]: https://bugs.ruby-lang.org/issues/21861
[Feature #21932]: https://bugs.ruby-lang.org/issues/21932
[Feature #21942]: https://bugs.ruby-lang.org/issues/21942
[Feature #21951]: https://bugs.ruby-lang.org/issues/21951
[Feature #21979]: https://bugs.ruby-lang.org/issues/21979
[Feature #21981]: https://bugs.ruby-lang.org/issues/21981
[Feature #21998]: https://bugs.ruby-lang.org/issues/21998
[Feature #22010]: https://bugs.ruby-lang.org/issues/22010
[Feature #22067]: https://bugs.ruby-lang.org/issues/22067
[Feature #22097]: https://bugs.ruby-lang.org/issues/22097
[Feature #22118]: https://bugs.ruby-lang.org/issues/22118
[Feature #22135]: https://bugs.ruby-lang.org/issues/22135
[Feature #22137]: https://bugs.ruby-lang.org/issues/22137
[Feature #22138]: https://bugs.ruby-lang.org/issues/22138
[Feature #22139]: https://bugs.ruby-lang.org/issues/22139
[Feature #22175]: https://bugs.ruby-lang.org/issues/22175
[Feature #22185]: https://bugs.ruby-lang.org/issues/22185
[Feature #22205]: https://bugs.ruby-lang.org/issues/22205
[Feature #22212]: https://bugs.ruby-lang.org/issues/22212
[Feature #22213]: https://bugs.ruby-lang.org/issues/22213
[Feature #22222]: https://bugs.ruby-lang.org/issues/22222
[Feature #22226]: https://bugs.ruby-lang.org/issues/22226
[Feature #22227]: https://bugs.ruby-lang.org/issues/22227
[Feature #22232]: https://bugs.ruby-lang.org/issues/22232
[Feature #22236]: https://bugs.ruby-lang.org/issues/22236
[Feature #22238]: https://bugs.ruby-lang.org/issues/22238
[Feature #22255]: https://bugs.ruby-lang.org/issues/22255
[Feature #22274]: https://bugs.ruby-lang.org/issues/22274
[Feature #22277]: https://bugs.ruby-lang.org/issues/22277
[Feature #22279]: https://bugs.ruby-lang.org/issues/22279
[Feature #22297]: https://bugs.ruby-lang.org/issues/22297
[Feature #22309]: https://bugs.ruby-lang.org/issues/22309
[Feature #22312]: https://bugs.ruby-lang.org/issues/22312
[Feature #22376]: https://bugs.ruby-lang.org/issues/22376
[Feature #22379]: https://bugs.ruby-lang.org/issues/22379
[Feature #22395]: https://bugs.ruby-lang.org/issues/22395
[Feature #22400]: https://bugs.ruby-lang.org/issues/22400
[Feature #22402]: https://bugs.ruby-lang.org/issues/22402
[Feature #22408]: https://bugs.ruby-lang.org/issues/22408
[Feature #22441]: https://bugs.ruby-lang.org/issues/22441
[Feature #22444]: https://bugs.ruby-lang.org/issues/22444
[Feature #22466]: https://bugs.ruby-lang.org/issues/22466
[Feature #22482]: https://bugs.ruby-lang.org/issues/22482
[Feature #22483]: https://bugs.ruby-lang.org/issues/22483
[Feature #22503]: https://bugs.ruby-lang.org/issues/22503
[Feature #22549]: https://bugs.ruby-lang.org/issues/22549
[Feature #22611]: https://bugs.ruby-lang.org/issues/22611
[Feature #22726]: https://bugs.ruby-lang.org/issues/22726
[Feature #22732]: https://bugs.ruby-lang.org/issues/22732
[Feature #22744]: https://bugs.ruby-lang.org/issues/22744
[Feature #22782]: https://bugs.ruby-lang.org/issues/22782
[Misc #22180]: https://bugs.ruby-lang.org/issues/22180
[GH-15738]: https://github.com/ruby/ruby/pull/15738
[GH-15766]: https://github.com/ruby/ruby/pull/15766
[GH-16228]: https://github.com/ruby/ruby/pull/16228
[GH-16262]: https://github.com/ruby/ruby/pull/16262
[GH-16282]: https://github.com/ruby/ruby/pull/16282
[GH-16295]: https://github.com/ruby/ruby/pull/16295
[GH-16322]: https://github.com/ruby/ruby/pull/16322
[GH-16470]: https://github.com/ruby/ruby/pull/16470
[GH-16508]: https://github.com/ruby/ruby/pull/16508
[GH-16966]: https://github.com/ruby/ruby/pull/16966
[GH-17014]: https://github.com/ruby/ruby/pull/17014
[GH-17100]: https://github.com/ruby/ruby/pull/17100
[GH-17201]: https://github.com/ruby/ruby/pull/17201
[GH-17277]: https://github.com/ruby/ruby/pull/17277
[GH-17431]: https://github.com/ruby/ruby/pull/17431
[GH-17502]: https://github.com/ruby/ruby/pull/17502
[GH-17514]: https://github.com/ruby/ruby/pull/17514
[GH-17639]: https://github.com/ruby/ruby/pull/17639
[GH-17640]: https://github.com/ruby/ruby/pull/17640
[GH-17759]: https://github.com/ruby/ruby/pull/17759
[GH-18174]: https://github.com/ruby/ruby/pull/18174
[GH-18228]: https://github.com/ruby/ruby/pull/18228
[GH-18328]: https://github.com/ruby/ruby/pull/18328
[GH-18339]: https://github.com/ruby/ruby/pull/18339
[GH-18362]: https://github.com/ruby/ruby/pull/18362
[GH-18364]: https://github.com/ruby/ruby/pull/18364
[GH-18429]: https://github.com/ruby/ruby/pull/18429
[GH-18445]: https://github.com/ruby/ruby/pull/18445
[GH-18453]: https://github.com/ruby/ruby/pull/18453
[GH-18458]: https://github.com/ruby/ruby/pull/18458
[GH-18483]: https://github.com/ruby/ruby/pull/18483
[GH-18513]: https://github.com/ruby/ruby/pull/18513
[GH-18566]: https://github.com/ruby/ruby/pull/18566
[GH-18623]: https://github.com/ruby/ruby/pull/18623
[GH-18634]: https://github.com/ruby/ruby/pull/18634
[GH-18652]: https://github.com/ruby/ruby/pull/18652
[GH-18791]: https://github.com/ruby/ruby/pull/18791
[GH-18805]: https://github.com/ruby/ruby/pull/18805
[GH-18806]: https://github.com/ruby/ruby/pull/18806
[GH-18881]: https://github.com/ruby/ruby/pull/18881
[GH-18922]: https://github.com/ruby/ruby/pull/18922
[GH-18976]: https://github.com/ruby/ruby/pull/18976
[GH-19010]: https://github.com/ruby/ruby/pull/19010
[GH-19014]: https://github.com/ruby/ruby/pull/19014
[GH-19015]: https://github.com/ruby/ruby/pull/19015
[GH-19056]: https://github.com/ruby/ruby/pull/19056
[GH-19059]: https://github.com/ruby/ruby/pull/19059
[GH-19070]: https://github.com/ruby/ruby/pull/19070
[GH-19074]: https://github.com/ruby/ruby/pull/19074
[GH-19097]: https://github.com/ruby/ruby/pull/19097
[GH-19122]: https://github.com/ruby/ruby/pull/19122
[GH-19147]: https://github.com/ruby/ruby/pull/19147
[GH-19185]: https://github.com/ruby/ruby/pull/19185
[GH-19333]: https://github.com/ruby/ruby/pull/19333
[GH-19383]: https://github.com/ruby/ruby/pull/19383
[GH-19476]: https://github.com/ruby/ruby/pull/19476
[GH-19491]: https://github.com/ruby/ruby/pull/19491
[GH-19553]: https://github.com/ruby/ruby/pull/19553
[GH-19879]: https://github.com/ruby/ruby/pull/19879
[GH-19890]: https://github.com/ruby/ruby/pull/19890
[GH-19921]: https://github.com/ruby/ruby/pull/19921
[GH-19947]: https://github.com/ruby/ruby/pull/19947
[GH-20137]: https://github.com/ruby/ruby/pull/20137
[GH-20197]: https://github.com/ruby/ruby/pull/20197
[GH-20687]: https://github.com/ruby/ruby/pull/20687
[GH-21038]: https://github.com/ruby/ruby/pull/21038
[GH-21100]: https://github.com/ruby/ruby/pull/21100
[GH-net-http #355]: https://github.com/ruby/net-http/pull/355
[GH-openssl #1061]: https://github.com/ruby/openssl/pull/1061
[GH-openssl #1062]: https://github.com/ruby/openssl/pull/1062
[GH-psych #805]: https://github.com/ruby/psych/pull/805
[GH-resolv #153]: https://github.com/ruby/resolv/pull/153
[GH-rubygems #9615]: https://github.com/ruby/rubygems/pull/9615
[GH-rubygems #9637]: https://github.com/ruby/rubygems/pull/9637
[GH-rubygems #9697]: https://github.com/ruby/rubygems/pull/9697
[GH-rubygems #10174]: https://github.com/ruby/rubygems/pull/10174
[GH-shellwords #55]: https://github.com/ruby/shellwords/pull/55
[prism-v1.8.0]: https://github.com/ruby/prism/releases/tag/v1.8.0
[prism-v1.8.1]: https://github.com/ruby/prism/releases/tag/v1.8.1
[prism-v1.9.0]: https://github.com/ruby/prism/releases/tag/v1.9.0
[prism-v2.0.0.rc1]: https://github.com/ruby/prism/releases/tag/v2.0.0.rc1
[prism-v2.0.0.rc2]: https://github.com/ruby/prism/releases/tag/v2.0.0.rc2
[prism-v2.0.0]: https://github.com/ruby/prism/releases/tag/v2.0.0
[prism-v2.1.0]: https://github.com/ruby/prism/releases/tag/v2.1.0
[prism-v2.2.0]: https://github.com/ruby/prism/releases/tag/v2.2.0
[prism-v2.3.0]: https://github.com/ruby/prism/releases/tag/v2.3.0
[RubyGems-v4.0.4]: https://github.com/ruby/rubygems/releases/tag/v4.0.4
[RubyGems-v4.0.5]: https://github.com/ruby/rubygems/releases/tag/v4.0.5
[RubyGems-v4.0.6]: https://github.com/ruby/rubygems/releases/tag/v4.0.6
[RubyGems-v4.0.7]: https://github.com/ruby/rubygems/releases/tag/v4.0.7
[RubyGems-v4.0.8]: https://github.com/ruby/rubygems/releases/tag/v4.0.8
[RubyGems-v4.0.9]: https://github.com/ruby/rubygems/releases/tag/v4.0.9
[RubyGems-v4.0.10]: https://github.com/ruby/rubygems/releases/tag/v4.0.10
[RubyGems-v4.0.11]: https://github.com/ruby/rubygems/releases/tag/v4.0.11
[RubyGems-v4.0.12]: https://github.com/ruby/rubygems/releases/tag/v4.0.12
[RubyGems-v4.0.13]: https://github.com/ruby/rubygems/releases/tag/v4.0.13
[RubyGems-v4.0.14]: https://github.com/ruby/rubygems/releases/tag/v4.0.14
[RubyGems-v4.0.15]: https://github.com/ruby/rubygems/releases/tag/v4.0.15
[RubyGems-v4.0.16]: https://github.com/ruby/rubygems/releases/tag/v4.0.16
[RubyGems-v4.0.17]: https://github.com/ruby/rubygems/releases/tag/v4.0.17
[RubyGems-v4.0.18]: https://github.com/ruby/rubygems/releases/tag/v4.0.18
[RubyGems-v4.0.19]: https://github.com/ruby/rubygems/releases/tag/v4.0.19
[RubyGems-v4.0.20]: https://github.com/ruby/rubygems/releases/tag/v4.0.20
[RubyGems-v4.0.21]: https://github.com/ruby/rubygems/releases/tag/v4.0.21
[RubyGems-v4.0.22]: https://github.com/ruby/rubygems/releases/tag/v4.0.22
[RubyGems-v4.0.23]: https://github.com/ruby/rubygems/releases/tag/v4.0.23
[RubyGems-v4.0.24]: https://github.com/ruby/rubygems/releases/tag/v4.0.24
[RubyGems-v4.0.25]: https://github.com/ruby/rubygems/releases/tag/v4.0.25
[RubyGems-v4.0.26]: https://github.com/ruby/rubygems/releases/tag/v4.0.26
[RubyGems-v4.1.0.beta1]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta1
[RubyGems-v4.1.0.beta2]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta2
[RubyGems-v4.1.0.beta3]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta3
[RubyGems-v4.1.0]: https://github.com/ruby/rubygems/releases/tag/v4.1.0
[RubyGems-v4.1.1]: https://github.com/ruby/rubygems/releases/tag/v4.1.1
[RubyGems-v4.1.2]: https://github.com/ruby/rubygems/releases/tag/v4.1.2
[RubyGems-v4.1.3]: https://github.com/ruby/rubygems/releases/tag/v4.1.3
[RubyGems-v4.1.4]: https://github.com/ruby/rubygems/releases/tag/v4.1.4
[bundler-v4.0.4]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.4
[bundler-v4.0.5]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.5
[bundler-v4.0.6]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.6
[bundler-v4.0.7]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.7
[bundler-v4.0.8]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.8
[bundler-v4.0.9]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.9
[bundler-v4.0.10]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.10
[bundler-v4.0.11]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.11
[bundler-v4.0.12]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.12
[bundler-v4.0.13]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.13
[bundler-v4.0.14]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.14
[bundler-v4.0.15]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.15
[bundler-v4.0.16]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.16
[bundler-v4.0.17]: https://github.com/ruby/rubygems/releases/tag/bundler-v4.0.17
[bundler-v4.0.18]: https://github.com/ruby/rubygems/releases/tag/v4.0.18
[bundler-v4.0.19]: https://github.com/ruby/rubygems/releases/tag/v4.0.19
[bundler-v4.0.20]: https://github.com/ruby/rubygems/releases/tag/v4.0.20
[bundler-v4.0.21]: https://github.com/ruby/rubygems/releases/tag/v4.0.21
[bundler-v4.0.22]: https://github.com/ruby/rubygems/releases/tag/v4.0.22
[bundler-v4.0.23]: https://github.com/ruby/rubygems/releases/tag/v4.0.23
[bundler-v4.0.24]: https://github.com/ruby/rubygems/releases/tag/v4.0.24
[bundler-v4.0.25]: https://github.com/ruby/rubygems/releases/tag/v4.0.25
[bundler-v4.0.26]: https://github.com/ruby/rubygems/releases/tag/v4.0.26
[bundler-v4.1.0.beta1]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta1
[bundler-v4.1.0.beta2]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta2
[bundler-v4.1.0.beta3]: https://github.com/ruby/rubygems/releases/tag/v4.1.0.beta3
[bundler-v4.1.0]: https://github.com/ruby/rubygems/releases/tag/v4.1.0
[bundler-v4.1.1]: https://github.com/ruby/rubygems/releases/tag/v4.1.1
[bundler-v4.1.2]: https://github.com/ruby/rubygems/releases/tag/v4.1.2
[bundler-v4.1.3]: https://github.com/ruby/rubygems/releases/tag/v4.1.3
[bundler-v4.1.4]: https://github.com/ruby/rubygems/releases/tag/v4.1.4
[date-v3.6.0]: https://github.com/ruby/date/releases/tag/v3.6.0
[date-v3.7.0]: https://github.com/ruby/date/releases/tag/v3.7.0
[date-v3.7.1]: https://github.com/ruby/date/releases/tag/v3.7.1
[delegate-v0.7.0]: https://github.com/ruby/delegate/releases/tag/v0.7.0
[digest-v3.3.0]: https://github.com/ruby/digest/releases/tag/v3.3.0
[digest-v3.3.1]: https://github.com/ruby/digest/releases/tag/v3.3.1
[erb-v6.0.1.1]: https://github.com/ruby/erb/releases/tag/v6.0.1.1
[erb-v6.0.2]: https://github.com/ruby/erb/releases/tag/v6.0.2
[erb-v6.0.3]: https://github.com/ruby/erb/releases/tag/v6.0.3
[erb-v6.0.4]: https://github.com/ruby/erb/releases/tag/v6.0.4
[erb-v6.0.5]: https://github.com/ruby/erb/releases/tag/v6.0.5
[erb-v6.0.6]: https://github.com/ruby/erb/releases/tag/v6.0.6
[erb-v6.0.7]: https://github.com/ruby/erb/releases/tag/v6.0.7
[erb-v6.1.0]: https://github.com/ruby/erb/releases/tag/v6.1.0
[etc-v1.5.0]: https://github.com/ruby/etc/releases/tag/v1.5.0
[etc-v1.5.1]: https://github.com/ruby/etc/releases/tag/v1.5.1
[fileutils-v1.8.1]: https://github.com/ruby/fileutils/releases/tag/v1.8.1
[fileutils-v1.8.2]: https://github.com/ruby/fileutils/releases/tag/v1.8.2
[io-console-v0.9.0]: https://github.com/ruby/io-console/releases/tag/v0.9.0
[io-console-v0.9.1]: https://github.com/ruby/io-console/releases/tag/v0.9.1
[io-console-v0.9.2]: https://github.com/ruby/io-console/releases/tag/v0.9.2
[io-console-v0.9.3]: https://github.com/ruby/io-console/releases/tag/v0.9.3
[io-console-v0.9.4]: https://github.com/ruby/io-console/releases/tag/v0.9.4
[io-console-v0.9.5]: https://github.com/ruby/io-console/releases/tag/v0.9.5
[io-console-v0.9.6]: https://github.com/ruby/io-console/releases/tag/v0.9.6
[ipaddr-v1.2.9]: https://github.com/ruby/ipaddr/releases/tag/v1.2.9
[ipaddr-v1.3.0]: https://github.com/ruby/ipaddr/releases/tag/v1.3.0
[ipaddr-v1.3.1]: https://github.com/ruby/ipaddr/releases/tag/v1.3.1
[ipaddr-v1.3.2]: https://github.com/ruby/ipaddr/releases/tag/v1.3.2
[json-v2.18.1]: https://github.com/ruby/json/releases/tag/v2.18.1
[json-v2.18.2]: https://github.com/ruby/json/releases/tag/v2.18.2
[json-v2.18.3]: https://github.com/ruby/json/releases/tag/v2.18.3
[json-v2.18.4]: https://github.com/ruby/json/releases/tag/v2.18.4
[json-v2.18.5]: https://github.com/ruby/json/releases/tag/v2.18.5
[json-v2.19.0]: https://github.com/ruby/json/releases/tag/v2.19.0
[json-v2.19.1]: https://github.com/ruby/json/releases/tag/v2.19.1
[json-v2.19.2]: https://github.com/ruby/json/releases/tag/v2.19.2
[json-v2.19.3]: https://github.com/ruby/json/releases/tag/v2.19.3
[json-v2.19.4]: https://github.com/ruby/json/releases/tag/v2.19.4
[json-v2.19.5]: https://github.com/ruby/json/releases/tag/v2.19.5
[json-v2.19.6]: https://github.com/ruby/json/releases/tag/v2.19.6
[json-v2.19.7]: https://github.com/ruby/json/releases/tag/v2.19.7
[json-v2.19.8]: https://github.com/ruby/json/releases/tag/v2.19.8
[json-v2.19.9]: https://github.com/ruby/json/releases/tag/v2.19.9
[json-v2.20.0]: https://github.com/ruby/json/releases/tag/v2.20.0
[json-v2.21.0]: https://github.com/ruby/json/releases/tag/v2.21.0
[json-v2.21.2]: https://github.com/ruby/json/releases/tag/v2.21.2
[json-v3.0.0.rc1]: https://github.com/ruby/json/releases/tag/v3.0.0.rc1
[json-v3.0.0]: https://github.com/ruby/json/releases/tag/v3.0.0
[json-v3.0.1]: https://github.com/ruby/json/releases/tag/v3.0.1
[json-v3.0.2]: https://github.com/ruby/json/releases/tag/v3.0.2
[json-v3.1.0]: https://github.com/ruby/json/releases/tag/v3.1.0
[json-v3.2.0]: https://github.com/ruby/json/releases/tag/v3.2.0
[json-v3.3.0]: https://github.com/ruby/json/releases/tag/v3.3.0
[json-v3.3.1]: https://github.com/ruby/json/releases/tag/v3.3.1
[json-v3.3.2]: https://github.com/ruby/json/releases/tag/v3.3.2
[net-http-v0.10.0]: https://github.com/ruby/net-http/releases/tag/v0.10.0
[net-http-v0.11.0]: https://github.com/ruby/net-http/releases/tag/v0.11.0
[net-http-v0.11.1]: https://github.com/ruby/net-http/releases/tag/v0.11.1
[net-protocol-v0.3.0]: https://github.com/ruby/net-protocol/releases/tag/v0.3.0
[net-protocol-v0.4.0]: https://github.com/ruby/net-protocol/releases/tag/v0.4.0
[open3-v0.3.0]: https://github.com/ruby/open3/releases/tag/v0.3.0
[open3-v0.3.1]: https://github.com/ruby/open3/releases/tag/v0.3.1
[openssl-v4.0.1]: https://github.com/ruby/openssl/releases/tag/v4.0.1
[openssl-v4.0.2]: https://github.com/ruby/openssl/releases/tag/v4.0.2
[openssl-v4.1.0]: https://github.com/ruby/openssl/releases/tag/v4.1.0
[pp-v0.6.4]: https://github.com/ruby/pp/releases/tag/v0.6.4
[prettyprint-v0.2.1]: https://github.com/ruby/prettyprint/releases/tag/v0.2.1
[psych-v5.4.0]: https://github.com/ruby/psych/releases/tag/v5.4.0
[psych-v5.5.0]: https://github.com/ruby/psych/releases/tag/v5.5.0
[psych-v5.5.1]: https://github.com/ruby/psych/releases/tag/v5.5.1
[psych-v5.5.2]: https://github.com/ruby/psych/releases/tag/v5.5.2
[psych-v5.5.3]: https://github.com/ruby/psych/releases/tag/v5.5.3
[psych-v5.5.4]: https://github.com/ruby/psych/releases/tag/v5.5.4
[resolv-v0.7.1]: https://github.com/ruby/resolv/releases/tag/v0.7.1
[resolv-v0.7.2]: https://github.com/ruby/resolv/releases/tag/v0.7.2
[resolv-v0.8.0]: https://github.com/ruby/resolv/releases/tag/v0.8.0
[resolv-v0.8.1]: https://github.com/ruby/resolv/releases/tag/v0.8.1
[resolv-v0.8.2]: https://github.com/ruby/resolv/releases/tag/v0.8.2
[resolv-v0.8.3]: https://github.com/ruby/resolv/releases/tag/v0.8.3
[shellwords-v0.3.0]: https://github.com/ruby/shellwords/releases/tag/v0.3.0
[stringio-v3.2.1]: https://github.com/ruby/stringio/releases/tag/v3.2.1
[stringio-v3.2.2]: https://github.com/ruby/stringio/releases/tag/v3.2.2
[stringio-v3.2.3]: https://github.com/ruby/stringio/releases/tag/v3.2.3
[strscan-v3.1.7]: https://github.com/ruby/strscan/releases/tag/v3.1.7
[strscan-v3.1.8]: https://github.com/ruby/strscan/releases/tag/v3.1.8
[strscan-v3.1.9]: https://github.com/ruby/strscan/releases/tag/v3.1.9
[strscan-v3.2.0]: https://github.com/ruby/strscan/releases/tag/v3.2.0
[strscan-v3.2.1]: https://github.com/ruby/strscan/releases/tag/v3.2.1
[syntax_suggest-v3.1.0]: https://github.com/ruby/syntax_suggest/releases/tag/v3.1.0
[tempfile-v0.3.2]: https://github.com/ruby/tempfile/releases/tag/v0.3.2
[time-v0.5.0]: https://github.com/ruby/time/releases/tag/v0.5.0
[timeout-v0.6.1]: https://github.com/ruby/timeout/releases/tag/v0.6.1
[tmpdir-v0.3.2]: https://github.com/ruby/tmpdir/releases/tag/v0.3.2
[un-v0.4.0]: https://github.com/ruby/un/releases/tag/v0.4.0
[uri-v1.1.2]: https://github.com/ruby/uri/releases/tag/v1.1.2
[uri-v1.1.3]: https://github.com/ruby/uri/releases/tag/v1.1.3
[uri-v1.1.4]: https://github.com/ruby/uri/releases/tag/v1.1.4
[zlib-v3.2.3]: https://github.com/ruby/zlib/releases/tag/v3.2.3
[zlib-v3.2.4]: https://github.com/ruby/zlib/releases/tag/v3.2.4
[zlib-v3.3.0]: https://github.com/ruby/zlib/releases/tag/v3.3.0
[zlib-v3.3.1]: https://github.com/ruby/zlib/releases/tag/v3.3.1
[zlib-v3.3.2]: https://github.com/ruby/zlib/releases/tag/v3.3.2
[zlib-v3.3.3]: https://github.com/ruby/zlib/releases/tag/v3.3.3
[power_assert-v3.1.0]: https://github.com/ruby/power_assert/releases/tag/v3.1.0
[power_assert-v3.1.1]: https://github.com/ruby/power_assert/releases/tag/v3.1.1
[rake-v13.4.0]: https://github.com/ruby/rake/releases/tag/v13.4.0
[rake-v13.4.1]: https://github.com/ruby/rake/releases/tag/v13.4.1
[rake-v13.4.2]: https://github.com/ruby/rake/releases/tag/v13.4.2
[test-unit-3.7.6]: https://github.com/test-unit/test-unit/releases/tag/3.7.6
[test-unit-3.7.7]: https://github.com/test-unit/test-unit/releases/tag/3.7.7
[test-unit-3.7.8]: https://github.com/test-unit/test-unit/releases/tag/3.7.8
[test-unit-3.7.9]: https://github.com/test-unit/test-unit/releases/tag/3.7.9
[test-unit-3.8.0]: https://github.com/test-unit/test-unit/releases/tag/3.8.0
[rexml-v3.4.5]: https://github.com/ruby/rexml/releases/tag/v3.4.5
[rexml-v3.4.6]: https://github.com/ruby/rexml/releases/tag/v3.4.6
[rexml-v3.4.7]: https://github.com/ruby/rexml/releases/tag/v3.4.7
[rexml-v3.4.8]: https://github.com/ruby/rexml/releases/tag/v3.4.8
[rexml-v3.4.9]: https://github.com/ruby/rexml/releases/tag/v3.4.9
[rexml-v3.5.0]: https://github.com/ruby/rexml/releases/tag/v3.5.0
[rexml-v3.5.1]: https://github.com/ruby/rexml/releases/tag/v3.5.1
[rexml-v3.5.2]: https://github.com/ruby/rexml/releases/tag/v3.5.2
[rss-0.3.3]: https://github.com/ruby/rss/releases/tag/0.3.3
[rss-0.3.4]: https://github.com/ruby/rss/releases/tag/0.3.4
[net-imap-v0.6.3]: https://github.com/ruby/net-imap/releases/tag/v0.6.3
[net-imap-v0.6.4]: https://github.com/ruby/net-imap/releases/tag/v0.6.4
[net-imap-v0.6.4.1]: https://github.com/ruby/net-imap/releases/tag/v0.6.4.1
[net-imap-v0.6.5]: https://github.com/ruby/net-imap/releases/tag/v0.6.5
[net-imap-v0.6.6]: https://github.com/ruby/net-imap/releases/tag/v0.6.6
[net-imap-v0.6.7]: https://github.com/ruby/net-imap/releases/tag/v0.6.7
[net-imap-v0.6.8]: https://github.com/ruby/net-imap/releases/tag/v0.6.8
[net-imap-v0.6.9]: https://github.com/ruby/net-imap/releases/tag/v0.6.9
[net-imap-v0.6.10]: https://github.com/ruby/net-imap/releases/tag/v0.6.10
[net-imap-v0.7.0]: https://github.com/ruby/net-imap/releases/tag/v0.7.0
[net-smtp-v0.5.2]: https://github.com/ruby/net-smtp/releases/tag/v0.5.2
[rbs-v3.10.1]: https://github.com/ruby/rbs/releases/tag/v3.10.1
[rbs-v3.10.2]: https://github.com/ruby/rbs/releases/tag/v3.10.2
[rbs-v3.10.3]: https://github.com/ruby/rbs/releases/tag/v3.10.3
[rbs-v3.10.4]: https://github.com/ruby/rbs/releases/tag/v3.10.4
[rbs-v4.0.0.dev.1]: https://github.com/ruby/rbs/releases/tag/v4.0.0.dev.1
[rbs-v4.0.0.dev.2]: https://github.com/ruby/rbs/releases/tag/v4.0.0.dev.2
[rbs-v4.0.0.dev.3]: https://github.com/ruby/rbs/releases/tag/v4.0.0.dev.3
[rbs-v4.0.0.dev.4]: https://github.com/ruby/rbs/releases/tag/v4.0.0.dev.4
[rbs-v4.0.0.dev.5]: https://github.com/ruby/rbs/releases/tag/v4.0.0.dev.5
[rbs-v4.0.0]: https://github.com/ruby/rbs/releases/tag/v4.0.0
[rbs-v4.0.1.dev.1]: https://github.com/ruby/rbs/releases/tag/v4.0.1.dev.1
[rbs-v4.0.1.dev.2]: https://github.com/ruby/rbs/releases/tag/v4.0.1.dev.2
[rbs-v4.0.1]: https://github.com/ruby/rbs/releases/tag/v4.0.1
[rbs-v4.0.2]: https://github.com/ruby/rbs/releases/tag/v4.0.2
[rbs-v4.0.3]: https://github.com/ruby/rbs/releases/tag/v4.0.3
[rbs-v4.1.0.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.1.0.pre.1
[rbs-v4.1.0.pre.2]: https://github.com/ruby/rbs/releases/tag/v4.1.0.pre.2
[rbs-v4.1.0]: https://github.com/ruby/rbs/releases/tag/v4.1.0
[rbs-v4.1.1.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.1.1.pre.1
[rbs-v4.1.1]: https://github.com/ruby/rbs/releases/tag/v4.1.1
[rbs-v4.1.2]: https://github.com/ruby/rbs/releases/tag/v4.1.2
[rbs-v4.1.3]: https://github.com/ruby/rbs/releases/tag/v4.1.3
[rbs-v4.2.0.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.2.0.pre.1
[rbs-v4.2.0]: https://github.com/ruby/rbs/releases/tag/v4.2.0
[rbs-v4.2.1.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.2.1.pre.1
[rbs-v4.3.0.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.3.0.pre.1
[rbs-v4.3.0.pre.2]: https://github.com/ruby/rbs/releases/tag/v4.3.0.pre.2
[rbs-v4.3.0]: https://github.com/ruby/rbs/releases/tag/v4.3.0
[rbs-v4.4.0.pre.1]: https://github.com/ruby/rbs/releases/tag/v4.4.0.pre.1
[rbs-v4.4.0.pre.2]: https://github.com/ruby/rbs/releases/tag/v4.4.0.pre.2
[rbs-v4.4.0.pre.3]: https://github.com/ruby/rbs/releases/tag/v4.4.0.pre.3
[rbs-v4.4.0]: https://github.com/ruby/rbs/releases/tag/v4.4.0
[debug-v1.11.2]: https://github.com/ruby/debug/releases/tag/v1.11.2
[debug-v1.12.0]: https://github.com/ruby/debug/releases/tag/v1.12.0
[debug-v1.13.0]: https://github.com/ruby/debug/releases/tag/v1.13.0
[debug-v1.13.1]: https://github.com/ruby/debug/releases/tag/v1.13.1
[debug-v1.13.2]: https://github.com/ruby/debug/releases/tag/v1.13.2
[debug-v1.13.3]: https://github.com/ruby/debug/releases/tag/v1.13.3
[bigdecimal-v4.1.0]: https://github.com/ruby/bigdecimal/releases/tag/v4.1.0
[bigdecimal-v4.1.1]: https://github.com/ruby/bigdecimal/releases/tag/v4.1.1
[bigdecimal-v4.1.2]: https://github.com/ruby/bigdecimal/releases/tag/v4.1.2
[bigdecimal-v4.1.3]: https://github.com/ruby/bigdecimal/releases/tag/v4.1.3
[bigdecimal-v4.1.4]: https://github.com/ruby/bigdecimal/releases/tag/v4.1.4
[resolv-replace-v0.2.0]: https://github.com/ruby/resolv-replace/releases/tag/v0.2.0
[rinda-v0.2.1]: https://github.com/ruby/rinda/releases/tag/v0.2.1
[drb-v2.3.0]: https://github.com/ruby/drb/releases/tag/v2.3.0
[drb-v2.3.1]: https://github.com/ruby/drb/releases/tag/v2.3.1
[drb-v2.3.2]: https://github.com/ruby/drb/releases/tag/v2.3.2
[nkf-v0.3.0]: https://github.com/ruby/nkf/releases/tag/v0.3.0
[syslog-v0.4.0]: https://github.com/ruby/syslog/releases/tag/v0.4.0
[csv-v3.3.6]: https://github.com/ruby/csv/releases/tag/v3.3.6
[csv-v3.3.7]: https://github.com/ruby/csv/releases/tag/v3.3.7
[csv-v3.3.8]: https://github.com/ruby/csv/releases/tag/v3.3.8
[csv-v3.3.9]: https://github.com/ruby/csv/releases/tag/v3.3.9
[repl_type_completor-v0.1.13]: https://github.com/ruby/repl_type_completor/releases/tag/v0.1.13
[repl_type_completor-v0.1.14]: https://github.com/ruby/repl_type_completor/releases/tag/v0.1.14
[repl_type_completor-v0.1.15]: https://github.com/ruby/repl_type_completor/releases/tag/v0.1.15
[repl_type_completor-v0.1.16]: https://github.com/ruby/repl_type_completor/releases/tag/v0.1.16
[repl_type_completor-v0.1.17]: https://github.com/ruby/repl_type_completor/releases/tag/v0.1.17
[pstore-v0.2.1]: https://github.com/ruby/pstore/releases/tag/v0.2.1
[pstore-v0.3.0]: https://github.com/ruby/pstore/releases/tag/v0.3.0
[rdoc-v7.0.4]: https://github.com/ruby/rdoc/releases/tag/v7.0.4
[rdoc-v7.1.0]: https://github.com/ruby/rdoc/releases/tag/v7.1.0
[rdoc-v7.2.0]: https://github.com/ruby/rdoc/releases/tag/v7.2.0
[rdoc-v8.0.0]: https://github.com/ruby/rdoc/releases/tag/v8.0.0
[rdoc-v8.1.0]: https://github.com/ruby/rdoc/releases/tag/v8.1.0
[rdoc-v8.2.0]: https://github.com/ruby/rdoc/releases/tag/v8.2.0
[win32ole-v1.9.3]: https://github.com/ruby/win32ole/releases/tag/v1.9.3
[irb-v1.17.0]: https://github.com/ruby/irb/releases/tag/v1.17.0
[irb-v1.18.0]: https://github.com/ruby/irb/releases/tag/v1.18.0
[irb-v1.19.0]: https://github.com/ruby/irb/releases/tag/v1.19.0
[reline-v0.7.0]: https://github.com/ruby/reline/releases/tag/v0.7.0
[reline-v0.8.0]: https://github.com/ruby/reline/releases/tag/v0.8.0
[fiddle-v1.1.9]: https://github.com/ruby/fiddle/releases/tag/v1.1.9
