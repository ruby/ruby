# NEWS for Ruby 4.2.0

This document is a list of user-visible feature changes
since the **4.1.0** release, except for bug fixes.

Note that each entry is kept to a minimum, see links for details.

## Language changes

## Core classes updates

Note: We're only listing outstanding class updates.

## Stdlib updates

### The following bundled gems are added.

* minitest 6.1.0
* power_assert 3.1.1
* rake 13.4.2
  * 13.4.1 to [v13.4.2][rake-v13.4.2]
* test-unit 3.8.0
* rexml 3.5.3
  * 3.5.2 to [v3.5.3][rexml-v3.5.3]
* rss 0.3.4
* net-imap 0.7.0
* net-smtp 0.5.2
* matrix 0.4.3
* prime 0.1.4
* rbs 4.4.0
  * 4.4.0 to [v4.4.1][rbs-v4.4.1]
* typeprof 0.33.3
* debug 1.13.3
* racc 1.8.1
* mutex_m 0.3.0
* getoptlong 0.2.1
* base64 0.3.0
* bigdecimal 4.1.4
* observer 0.1.2
* abbrev 0.1.2
* resolv-replace 0.2.0
* rinda 0.2.1
* drb 2.3.2
* nkf 0.3.0
* syslog 0.4.0
* csv 3.4.0
* repl_type_completor 0.1.18
* ostruct 0.6.3
* pstore 0.3.0
* benchmark 0.5.0
* logger 1.7.0
* rdoc 8.2.0
* prism 2.3.0
* win32ole 1.9.3
* irb 1.19.0
* reline 0.8.0
* readline 0.0.4
* fiddle 1.1.9
* tsort 0.2.0
* win32-registry 0.1.2

### The following default gems are added.

* RubyGems 4.2.0.dev
* bundler 4.2.0.dev
* date 3.7.1
* delegate 0.7.0
* did_you_mean 2.0.1
  * 2.0.0 to [v2.0.1][did_you_mean-v2.0.1]
* digest 3.3.1
* english 0.8.1
* erb 6.1.0
* error_highlight 0.7.4
* etc 1.5.1
* fcntl 1.3.0
* fileutils 1.8.2
* find 0.2.0
* forwardable 1.4.0
* io-console 0.9.6
* io-nonblock 0.3.2
* io-wait 999.999.999
* ipaddr 1.3.2
* json 3.3.2
* net-http 0.11.1
* net-protocol 0.4.0
* open-uri 0.5.0
* open3 0.3.1
* openssl 4.1.0
* optparse 0.8.1
* pp 0.6.4
* prettyprint 0.2.1
* psych 5.5.5
  * 5.5.4 to [v5.5.5][psych-v5.5.5]
* resolv 0.8.3
* ruby2_keywords 0.0.5
* securerandom 0.4.1
* shellwords 0.3.0
* singleton 0.3.0
* stringio 3.2.3
* strscan 3.2.1
* syntax_suggest 3.1.0
* tempfile 0.3.2
* time 0.5.0
* timeout 0.6.1
* tmpdir 0.3.2
* un 0.4.0
* uri 1.1.4
* weakref 0.1.4
* yaml 0.4.0
* zlib 3.3.3

We only list stdlib changes that are notable feature changes.

Other changes are listed in the following sections. We also listed release
history from the previous bundled version that is Ruby 4.0.0 if it has GitHub
releases.

### The following bundled gems are promoted from default gems.


### The following bundled gems are removed.

They are still available on rubygems.org and can be installed with
`gem install`.  [[Feature #21835]]

### The following default gems are updated.

* RubyGems 4.2.0.dev
* bundler 4.2.0.dev
* did_you_mean 2.0.1
  * 2.0.0 to [v2.0.1][did_you_mean-v2.0.1]
* io-wait 999.999.999
* psych 5.5.5
  * 5.5.4 to [v5.5.5][psych-v5.5.5]

### The following bundled gems are updated.

* rake 13.4.2
  * 13.4.1 to [v13.4.2][rake-v13.4.2]
* rexml 3.5.3
  * 3.5.2 to [v3.5.3][rexml-v3.5.3]
* rbs 4.4.1
  * 4.4.0 to [v4.4.1][rbs-v4.4.1]
* mutex_m 0.3.0
* resolv-replace 0.2.0

### RubyGems and Bundler

Ruby 4.1 bundles RubyGems and Bundler version 4.1. See the following links for details.

## Supported platforms

## Compatibility issues

## Stdlib compatibility issues

* Psych

    * Loading a document whose merge keys (`<<`) copy more than 1,000,000
      entries in total now raises `Psych::MergeLimitExceeded`.  The limit
      also applies to `Psych.unsafe_load` and cannot be changed.
      [[GH-psych #858]]

## C API updates

### Added C APIs

* `int onig_region_set_position(OnigRegion* region, int at,
  OnigPosition beg, OnigPosition end)`, similar to `onig_region_set`
  but accepts `OnigPosition`, was added for longer offsets.  The
  latter function is deprecated now.

### Embedded TypedData

### Float parsing and formatting

### Ractor-scoped GC address registration

### Type for lengths and indices

### Atomic operations

### Removed APIs

Additionally, `ruby/missing.h` no longer declares `crypt` if crypt(3) is
not defined.

## Implementation improvements

- The default garbage collector has been switched from a freelist allocator to a bump pointer allocator. [[GH-17201]]

### Ractor

A lot of work has gone into making Ractors more stable, performant, and usable. These improvements bring the Ractor implementation closer to leaving experimental status.

### M:N thread scheduler

## JIT

### ZJIT

### YJIT

## Miscellaneous changes

[GH-psych #858]: https://github.com/ruby/psych/pull/858
[rake-v13.4.2]: https://github.com/ruby/rake/releases/tag/v13.4.2
[rexml-v3.5.3]: https://github.com/ruby/rexml/releases/tag/v3.5.3
[rbs-v4.4.1]: https://github.com/ruby/rbs/releases/tag/v4.4.1
[did_you_mean-v2.0.1]: https://github.com/ruby/did_you_mean/releases/tag/v2.0.1
[psych-v5.5.5]: https://github.com/ruby/psych/releases/tag/v5.5.5
