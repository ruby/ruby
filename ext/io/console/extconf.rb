# frozen_string_literal: false
require 'mkmf'

# `--target-rbconfig` compatibility for Ruby 3.3 or earlier
# See https://bugs.ruby-lang.org/issues/20345
MakeMakefile::RbConfig ||= ::RbConfig

have_func("rb_interned_str_cstr") # Ruby 3.0
have_func("rb_ractor_local_storage_value_newkey") # Ruby 3.0
have_func("rb_io_descriptor", "ruby/io.h") # Ruby 3.1
have_func("rb_io_path", "ruby/io.h") # Ruby 3.3
have_func("rb_io_closed_p", "ruby/io.h") # Ruby 3.3
have_func("rb_io_open_descriptor", "ruby/io.h") # Ruby 3.3

is_wasi = /wasi/ =~ MakeMakefile::RbConfig::CONFIG["platform"]
# `ok` can be `true`, `false`, or `nil`:
#   * `true` : Required headers and functions available, proceed regular build.
#   * `false`: Required headers or functions not available, abort build.
#   * `nil`  : Unsupported compilation target, generate dummy Makefile.
#
# Skip building io/console on WASI, as it does not support termios.h.
ok = true if (RUBY_ENGINE == "ruby" && !is_wasi) || RUBY_ENGINE == "truffleruby"
hdr = nil
case
when macro_defined?("_WIN32", "")
  win32 = true
  # rb_w32_map_errno: 1.8.7
  vk_header = File.exist?("#$srcdir/win32_vk.list") ? "chksum" : "inc"
  vk_header = "#{'{$(srcdir)}' if $nmake == ?m}win32_vk.#{vk_header}"
when hdr = %w"termios.h termio.h".find {|h| have_header(h)}
  have_func("cfmakeraw", hdr)
when have_header(hdr = "sgtty.h")
  %w"stty gtty".each {|f| have_func(f, hdr)}
else
  ok = false
end if ok
case ok
when true
  have_header("sys/ioctl.h") if hdr
  # rb_check_hash_type: 1.9.3
  # rb_io_get_write_io: 1.9.1
  # rb_cloexec_open: 2.0.0
  # rb_funcallv: 2.1.0
  # RARRAY_CONST_PTR: 2.1.0
  # rb_sym2str: 2.2.0
  if have_macro("HAVE_RUBY_FIBER_SCHEDULER_H")
    $defs << "-D""HAVE_RB_IO_WAIT=1"
  elsif have_func("rb_scheduler_timeout") # Ruby 3.0 (internal)
    have_func("rb_io_wait") # Ruby 3.0
  end
  have_func("rb_category_warn")
  have_const("RB_WARN_CATEGORY_DEPRECATED")
  unless win32
    if have_func("ttyname_r")
      ret = checking_for("type of ttyname_r()", "%s") {try_link(<<~C) ? "int" : "char *"}
          #{cpp_include %<unistd.h>}
          int t(void) {char name[1024]; return ttyname_r(0, name, sizeof(name)) % 1024;}
          #{MAIN_DOES_NOTHING('t')}
        C
      $defs << "-DTTYNAME_R_RETURNS_#{ret.tr_cpp}"
    else
      have_func("ttyname")
    end
  end
  have_func("rb_prepend_module") # not exported by TruffleRuby

  # win32_vk.inc is generated as ANSI-C by gperf 3.1 or later
  if (gperf = find_executable("gperf")) and
     /(\d+)\.(\d+)/ =~ IO.popen([gperf, "--version"], err: File::NULL, &:gets) and
     ([$1.to_i, $2.to_i] <=> [3, 1]) >= 0 and
     vk_mk = (File.read("#$srcdir/win32_vk.mk") rescue nil)
    # Do not remove the pregenerated files when building in the source directory.
    unless File.identical?($srcdir, ".")
      $cleanfiles.concat(%w'win32_vk.inc win32_vk.chksum')
    end
  end

  create_makefile("io/console") {|conf|
    conf << "###\n" "all: # the default target\n"
    if vk_header
      conf << <<~MK
        VK_HEADER = #{vk_header}
        console.#$OBJEXT: $(VK_HEADER)
      MK
    end
    if vk_mk
      unless conf.any? {|c| /^ *top_srcdir *=/.match?(c)}
        conf << "top_srcdir = $(srcdir)/../../..\n"
      end
      conf << depend_rules(vk_mk).join("")
    end
    conf
  }
when nil
  File.write("Makefile", dummy_makefile($srcdir).join(""))
end
