# frozen_string_literal: true
require 'mkmf'

config_string("strict_warnflags") {|w| $warnflags += " #{w}"}

unless try_compile("", "", werror: true)
  append_cflags("-Wno-default-const-init-field-unsafe")
end
append_cflags("-Wno-compound-token-split-by-macro") if RUBY_VERSION < "2.7."
have_func("rb_category_warn")
with_werror("", {:werror => true}) do |opt, |
  have_var("timezone", "time.h", opt)
  have_var("altzone", "time.h", opt)
end

have_func("rb_gc_mark_movable", "ruby.h") # RUBY_VERSION >= 2.7
have_const("RUBY_TYPED_EMBEDDABLE", "ruby.h") # RUBY_VERSION >= 3.3
have_func("rb_ractor_make_shareable", "ruby/ractor.h") # RUBY_VERSION >= 3.0, not TruffleRuby

# check if the declarations are exposed
have_func(%[rb_int_positive_pow(0, 0)], "ruby/util.h") # RUBY_VERSION >= 3.1
have_func(%[ruby_scan_digits("", 0, 0, NULL, NULL)], "ruby/util.h") # RUBY_VERSION >= 3.1

create_makefile('date_core')
