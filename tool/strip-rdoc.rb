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

  if path == File.expand_path("../include/ruby/internal/ctype.h", __dir__)
    # Preserve the GNU coreutils quotation's literal backtick in the output.
    src.sub!("with c being of type `char'") { "with c being of type \\`char'" }
  end
}
