# -*- mode: makefile-gmake; indent-tabs-mode: t -*-

# Put no definitions when Onigawara isn't configured
ifneq ($(ONIGAWARA_SUPPORT),no)

ONIGAWARA_SRC_FILES = $(wildcard \
	$(top_srcdir)/onigawara/Cargo.* \
	$(top_srcdir)/onigawara/src/*.rs \
	$(top_srcdir)/onigawara/src/*/*.rs \
	$(top_srcdir)/onigawara/src/*/*/*.rs \
	)

$(RUST_LIB): $(ONIGAWARA_SRC_FILES)

# Absolute path to match RUST_LIB rules to avoid picking
# the "target" dir in the source directory through VPATH.
BUILD_ONIGAWARA_LIBS = $(TOP_BUILD_DIR)/$(ONIGAWARA_LIBS)

# In a build where the regexp engine is the only Rust crate
ifneq ($(strip $(ONIGAWARA_LIBS)),)
$(BUILD_ONIGAWARA_LIBS): $(ONIGAWARA_SRC_FILES) target/.rustc-version
	$(ECHO) 'building Onigawara (release mode)'
	$(gnumake_recursive)$(Q) $(RUSTC) $(ONIGAWARA_RUSTC_ARGS)
else ifneq ($(strip $(RLIB_DIR)),) # combo build
# Absolute path to avoid VPATH ambiguity
ONIGAWARA_RLIB = $(TOP_BUILD_DIR)/$(RLIB_DIR)/libonigawara.rlib

$(ONIGAWARA_RLIB): $(ONIGAWARA_SRC_FILES) target/.rustc-version
	$(ECHO) 'building $(@F)'
	$(gnumake_recursive)$(Q) $(RUSTC) '-L$(@D)' $(ONIGAWARA_RUSTC_ARGS)

$(RUST_LIB): $(ONIGAWARA_RLIB)
RUST_CRATE_EXTERNS += --extern=onigawara --cfg 'feature="onigawara"'
endif # ifneq ($(strip $(ONIGAWARA_LIBS)),)

# Gives quick feedback about the regexp engine. Not a replacement for a full test run.
.PHONY: onigawara-check
onigawara-check: prism-srcs
ifneq ($(strip $(CARGO)),)
	$(CARGO) test -q --manifest-path='$(top_srcdir)/onigawara/Cargo.toml'
endif
	$(MAKE) test-all TEST_EXCLUDES='$(filter-out --name=!/memory_leak/,$(TEST_EXCLUDES))' \
	    TESTS='$(top_srcdir)/test/ruby/test_regexp.rb $(top_srcdir)/test/ruby/test_regexp_engines.rb' RUN_OPTS='--regexp-engine=onigawara'

endif # ifneq ($(ONIGAWARA_SUPPORT),no)
