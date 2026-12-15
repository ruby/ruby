#!ruby
# frozen_string_literal: true

# Input filter for the C API documentation.

path = File.expand_path(ARGF.filename)

print ARGF.binmode.read.tap {|src|
  # Strip the RDoc-only parts of comments.
  src.gsub!(%r|(/\*[!*])(?:(?!\*/).)+?^\s*\*\s?\-\-\s*$(.+?\*/)|m) {
    marker = $1
    comment = $2
    comment.sub!(%r|^\s*\*\s?\+\+\s*$.+?(\s*\*/)\z|m, '\\1')
    marker + comment
  }

  case path
  when File.expand_path("../include/ruby/internal/ctype.h", __dir__)
    # Preserve the GNU coreutils quotation's literal backtick in the output.
    src.sub!("with c being of type `char'") { "with c being of type \\`char'" }
  when File.expand_path("../prism/prism.h", __dir__)
    # Keep the Prism introduction as a separate page in the Ruby C API docs.
    src.sub!(/^([ \t]*\*[ \t]+)@mainpage\b[^\r\n]*/, '\1@page prism Prism')
  end
}
