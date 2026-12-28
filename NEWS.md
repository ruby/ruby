# NEWS for Ruby 4.3.0

This document is a list of user-visible feature changes
since the **4.2.0** release, except for bug fixes.

Note that each entry is kept to a minimum, see links for details.

## Language changes

## Core classes updates

Note: We're only listing outstanding class updates.

## Stdlib updates

### The following bundled gems are added.

### The following default gems are added.

We only list stdlib changes that are notable feature changes.

Other changes are listed in the following sections. We also listed release
history from the previous bundled version that is Ruby 4.0.0 if it has GitHub
releases.

### The following bundled gems are promoted from default gems.

### The following bundled gems are removed.

They are still available on rubygems.org and can be installed with
`gem install`.  [[Feature #21835]]

### The following default gems are updated.

### The following bundled gems are updated.

### RubyGems and Bundler

Ruby 4.1 bundles RubyGems and Bundler version 4.1. See the following links for details.

## Supported platforms

## Compatibility issues

## Stdlib compatibility issues

## C API updates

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

