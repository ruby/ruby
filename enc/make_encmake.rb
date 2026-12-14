#! ./miniruby

dir = File.expand_path("../..", __FILE__)
# The source lib directory provides the standard library for miniruby.
# Don't add it when running with baseruby to avoid loading both
# baseruby's cgi/escape.so and source cgi/escape.rb via erb.
$:.unshift("#{dir}/lib") unless defined?(CROSS_COMPILING)
$:.unshift(Dir.pwd, "#{dir}/tool/lib")
unless $".any? {|feat| File.basename(feat) == "mkmf.rb"}
  $" << "mkmf.rb"
  load File.expand_path("lib/mkmf.rb", dir)
end
require 'erb'

CONFIG['srcdir'] = RbConfig::CONFIG['srcdir']
CONFIG["MAKEDIRS"] ||= '$(MINIRUBY) -run -e mkdir -- -p'

BUILTIN_ENCS = []
BUILTIN_TRANSES = []
ENC_PATTERNS = []
NOENC_PATTERNS = []
TRANS_PATTERNS = []
NOTRANS_PATTERNS = []
module_type = :dynamic

until ARGV.empty?
  case ARGV[0]
  when /\A--builtin-encs=/
    BUILTIN_ENCS.concat $'.split.map {|e| File.basename(e, '.*') << '.c'}
    ARGV.shift
  when /\A--builtin-transes=/
    BUILTIN_TRANSES.concat $'.split.map {|e| File.basename(e, '.*') }
    ARGV.shift
  when /\A--encs=/
    ENC_PATTERNS.concat $'.split
    ARGV.shift
  when /\A--no-encs=/
    NOENC_PATTERNS.concat $'.split
    ARGV.shift
  when /\A--transes=/
    TRANS_PATTERNS.concat $'.split
    ARGV.shift
  when /\A--no-transes=/
    NOTRANS_PATTERNS.concat $'.split
    ARGV.shift
  when /\A--module$/
    ARGV.shift
  when /\A--modulestatic$/
    module_type = :static
    ARGV.shift
  else
    break
  end
end

ALPHANUMERIC_ORDER = proc {|e| e.scan(/(\d+)|(\D+)/).map {|n,a| a||[n.size,n.to_i]}.flatten}
def target_encodings
  encs = Dir.open($srcdir) {|d| d.grep(/.+\.c\z/)} - BUILTIN_ENCS - ["mktable.c", "encinit.c"]
  encs.each {|e| e.chomp!(".c")}
  encs.reject! {|e| !ENC_PATTERNS.any? {|p| File.fnmatch?(p, e)}} if !ENC_PATTERNS.empty?
  encs.reject! {|e| NOENC_PATTERNS.any? {|p| File.fnmatch?(p, e)}}
  encs = encs.sort_by(&ALPHANUMERIC_ORDER)
  deps = Hash.new {[]}
  inc_srcs = Hash.new {[]}
  default_deps = %w[regenc.h oniguruma.h config.h defines.h]
  encs.delete(db = "encdb")
  encs.each do |e|
    File.foreach("#$srcdir/#{e}.c") do |l|
      if /^\s*#\s*include\s+(?:"([^\"]+)"|<(ruby\/\sw+.h)>)/ =~ l
        n = $1 || $2
        if /\.c$/ =~ n
          inc_srcs[e] <<= $`
          n = "enc/#{n}"
        end
        deps[e] <<= n unless default_deps.include?(n)
      end
    end
  end
  class << inc_srcs; self; end.class_eval do
    define_method(:expand) do |d|
      d.map {|n| deps[n] | self.expand(self[n])}.flatten
    end
  end
  inc_srcs.each do |e, d|
    deps[e].concat(inc_srcs.expand(d))
  end
  encs.unshift(db)
  return encs, deps
end

def target_transcoders
  atrans = []
  trans = Dir.open($srcdir+"/trans") {|d|
    d.select {|e|
      if e.chomp!('.trans')
        atrans << e
        true
      elsif e.chomp!('.c')
        true
      end
    }
  }
  trans -= BUILTIN_TRANSES
  atrans -= BUILTIN_TRANSES
  trans.uniq!
  atrans.reject! {|e| !TRANS_PATTERNS.any? {|p| File.fnmatch?(p, e)}} if !TRANS_PATTERNS.empty?
  atrans.reject! {|e| NOTRANS_PATTERNS.any? {|p| File.fnmatch?(p, e)}}
  trans.reject! {|e| !TRANS_PATTERNS.any? {|p| File.fnmatch?(p, e)}} if !TRANS_PATTERNS.empty?
  trans.reject! {|e| NOTRANS_PATTERNS.any? {|p| File.fnmatch?(p, e)}}
  atrans = atrans.sort_by(&ALPHANUMERIC_ORDER)
  trans = trans.sort_by(&ALPHANUMERIC_ORDER)
  trans.delete(db = "transdb")
  trans.unshift(db)
  trans.compact!
  trans |= atrans
  trans.map! {|e| "trans/#{e}"}

  return atrans, trans
end

# The encoding libraries built with Naraku (configure --with-naraku), by
# naraku/sources.mk: a library for the base of each Naraku encoding that
# Ruby has, named as load_encoding names the library of the base, with the
# sources of the encoding and of its structure of the API of Onigmo.
# Returns the libraries, the sources of Naraku of each library, the headers
# of Naraku that each source includes, and the structures that each library
# registers by the names of their encodings in Ruby.
def naraku_encoding_libraries(naraku_dir)
  vars = {}
  names = {}
  text = File.read(File.join(naraku_dir, "sources.mk"))
  text.scan(/^# (\S+)\nNARAKU_ENCODING_(\w+)_SOURCES/) {|name, nk| names[nk] = name}
  text.gsub(/\\\n/, " ").scan(/^(\w+)[ \t]*=(.*)$/) {|name, value| vars[name] = value.split}
  ruby_names = Dir.glob("*.[ch]", base: $srcdir).flat_map do |fn|
    src = File.read(File.join($srcdir, fn))
    src.scan(/^OnigEncodingDefine\(\w+,\s*\w+\)\s*=\s*\{[^"]*"([^"]+)"/).flatten +
      src.scan(/^ENC_REPLICATE\(\s*"([^"]+)"/).flatten
  end
  ruby_names = ruby_names.to_h {|n| [n.upcase, n]}
  libname = proc {|nk| names.fetch(nk).downcase.gsub(/[^a-z0-9]/, "_")}
  builtin = %w[ascii_8bit us_ascii utf_8]
  encodings = Hash.new {|h, k| h[k] = []}
  sources = Hash.new {|h, k| h[k] = []}
  vars.fetch("NARAKU_ENCODINGS").each do |nk|
    name = ruby_names[names.fetch(nk).upcase] or next
    base = vars.fetch("NARAKU_ENCODING_#{nk}_BASE").first
    next if builtin.include?(nk)
    raise "#{name}: the base #{base} is builtin" if builtin.include?(base)
    lib = libname[base]
    onigmo = vars.fetch("NARAKU_ENCODING_#{nk}_ONIGMO_SOURCES")
    struct = onigmo.map {|src| File.read(File.join(naraku_dir, src))}.join[/^const OnigEncodingType (\w+) =/, 1]
    encodings[lib] << [name, struct]
    sources[lib] |= vars.fetch("NARAKU_ENCODING_#{nk}_SOURCES") + onigmo
  end
  include_dir = File.join(naraku_dir, "include")
  includes = Hash.new do |h, path|
    h[path] = []
    h[path] = File.read(path).scan(/^\s*#\s*include\s+<(naraku[\/_][^>]+)>/).flatten.flat_map do |n|
      [n, *h[File.join(include_dir, n)]]
    end.uniq
  end
  headers = sources.values.flatten.uniq.to_h do |src|
    [src, includes[File.join(naraku_dir, src)].map {|n| "include/#{n}"}.sort]
  end
  return encodings.keys.sort_by(&ALPHANUMERIC_ORDER), sources, headers, encodings
end

# Writes the source of an encoding library built with Naraku, whose Init_
# function registers its encodings.
def write_naraku_encoding_library(lib, encodings)
  src = +<<~C
    #include "ruby/ruby.h"
    #include <naraku_onigmo.h>

    int rb_enc_register(const char *name, OnigEncoding encoding);
  C
  encodings.each {|_, onigmo| src << "extern const OnigEncodingType #{onigmo};\n"}
  src << <<~C

    void
    Init_#{lib}(void)
    {
  C
  encodings.each {|name, onigmo| src << "    rb_enc_register(\"#{name}\", &#{onigmo});\n"}
  src << "}\n"
  require "output"
  require "fileutils"
  FileUtils.mkdir_p("enc/naraku")
  Output.new(path: "enc/naraku/#{lib}.c", ifchange: true).write(src)
end

# Constants that "depend" needs.
MODULE_TYPE = module_type
if CONFIG["USE_NARAKU"] == "yes"
  libs, NARAKU_ENC_SOURCES, NARAKU_HEADERS, encodings = naraku_encoding_libraries(File.join(dir, "naraku"))
  libs.each {|lib| write_naraku_encoding_library(lib, encodings[lib])}
  NARAKU_ENC_LIBS = libs
  ENCS, ENC_DEPS = ["encdb", *libs], Hash.new {[]}
else
  NARAKU_ENC_LIBS, NARAKU_ENC_SOURCES, NARAKU_HEADERS = [], {}, {}
  ENCS, ENC_DEPS = target_encodings
end
ATRANS, TRANS = target_transcoders

depend = File.join(Dir.pwd, ".deps/enc/depend")
depend = File.join($srcdir, "depend") unless File.file?(depend)
if File.exist?(depend)
  erb = ERB.new(File.read(depend), trim_mode: '%')
  erb.filename = depend
  tmp = erb.result(binding)
  dep = "\n#### depend ####\n\n" + depend_rules(tmp).join
else
  dep = ""
end
mkin = File.read(File.join($srcdir, "Makefile.in"))
# Variables that should not be expanded in Makefile.in to allow
# overriding inherited variables at make-time.
not_expand_vars = %w(CFLAGS)
mkin.gsub!(/@(#{RbConfig::CONFIG.keys.join('|')})@/) do
  not_expand_vars.include?($1) ? CONFIG[$1] : RbConfig::CONFIG[$1]
end
File.open(ARGV[0], 'wb') {|f|
  f.puts mkin, dep
}
if MODULE_TYPE == :static
  filename = "encinit.c.erb"
  erb = ERB.new(File.read(File.join($srcdir, filename)), trim_mode: '%-')
  erb.filename = "enc/#{filename}"
  tmp = erb.result(binding)
  begin
    Dir.mkdir 'enc'
  rescue Errno::EEXIST
  end
  require 'output'
  Output.new(path: "enc/encinit.c", ifchange: true).write(tmp)
end
