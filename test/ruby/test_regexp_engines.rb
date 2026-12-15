# frozen_string_literal: false
require 'test/unit'
require_relative 'regexp_corpus'

# Compare patterns from the Ruby suite and other regexp dialects.
class TestRegexpEngines < Test::Unit::TestCase
  SOURCES = %w[
    test_regexp.rb test_m17n.rb test_m17n_comb.rb test_string.rb test_unicode_escape.rb
  ].map { |f| File.join(__dir__, f) } + Dir.glob(File.join(__dir__, "enc", "*.rb"))

  ENCODINGS = %w[UTF-8 US-ASCII ASCII-8BIT EUC-JP Windows-31J UTF-16LE].map { |e| Encoding.find(e) }

  # Optimizations that read the 256-byte map (Boyer-Moore skip or char map).
  MAP_OPTIMIZATIONS = [2, 3, 5, 6, 7]

  # Ruby rejects escapes that do not form a character of the encoding
  # before either engine sees the pattern.
  ESCAPE_ERRORS = /\A(?:too short escaped multibyte character|invalid multibyte escape)\b/

  def setup
    require '-test-/regexp'
    omit "Onigawara is not built" unless Bug::Regexp.onigawara_available?
  end

  def self.patterns
    @patterns ||= begin
      require 'ruby/prism'
      found = {}
      SOURCES.each do |file|
        Ruby::Prism.parse_file(file).value.breadth_first_search do |node|
          if node.is_a?(Ruby::Prism::RegularExpressionNode)
            opts = (node.ignore_case? ? 1 : 0) | (node.extended? ? 2 : 0) | (node.multi_line? ? 4 : 0)
            found[[node.content, opts]] = true
          end
          false
        end
      end
      found.keys
    end
  end

  def compile_both(src, opts)
    onigmo = Bug::Regexp.compile_info(:onigmo, src, opts)
    onigawara = Bug::Regexp.compile_info(:onigawara, src, opts)
    if onigmo.is_a?(Hash) && onigawara.is_a?(Hash)
      ignored = MAP_OPTIMIZATIONS.include?(onigmo[:optimize]) ? [] : [:map]
      # Onigmo sets the distances only along with an optimization.
      ignored += [:dmin, :dmax] if onigmo[:optimize] == 0
      ignored.each { |k| onigmo.delete(k); onigawara.delete(k) }
    end
    [onigmo, onigawara]
  end

  def rejected_by_ruby?(src, opts)
    Regexp.new(src, opts)
    false
  rescue RegexpError => e
    ESCAPE_ERRORS.match?(e.message.b)
  end

  def test_compiled_form
    verbose, $VERBOSE = $VERBOSE, nil
    diffs = []
    self.class.patterns.each do |content, opts|
      ENCODINGS.each do |enc|
        src = enc.ascii_compatible? ? content.b.force_encoding(enc) : (content.encode(enc) rescue next)
        next if rejected_by_ruby?(src, opts)
        onigmo, onigawara = compile_both(src, opts)
        diffs << [content, opts, enc, onigmo, onigawara] unless onigmo == onigawara
      end
    end
    assert_empty(diffs.first(5).map { |c, o, e, x, y|
      keys = (x.is_a?(Hash) && y.is_a?(Hash)) ? (x.keys | y.keys).reject { |k| x[k] == y[k] } : nil
      "#{c.inspect} opts=#{o} #{e}: #{keys ? keys.inspect : "#{x.inspect} vs #{y.inspect}"}"
    })
  ensure
    $VERBOSE = verbose
  end

  def check_example(dialect, enc, source, hit, miss)
    label = "#{dialect} #{enc} #{source.inspect}"
    pattern = "\\A(?:#{source})\\z".encode(enc)
    onigmo, onigawara = compile_both(pattern, 0)
    assert_kind_of(Hash, onigawara, label)
    assert_equal(onigmo, onigawara, label)

    re = Regexp.new(pattern, Regexp::FIXEDENCODING)
    hit = hit.encode(enc)
    miss = miss.encode(enc)
    assert_equal(hit, re.match(hit)&.to_s, label)
    assert_nil(re.match(miss), label)
    assert_equal(true, re.match?(hit), label)
    assert_equal(false, re.match?(miss), label)
  end

  def test_portable_patterns
    RegexpCorpus::PORTABLE.each do |dialect, examples|
      examples.product(ENCODINGS) do |example, enc|
        check_example(dialect, enc, *example)
      end
    end
  end

  def test_unicode_patterns
    RegexpCorpus::UNICODE.product(%w[UTF-8 UTF-16LE UTF-16BE UTF-32LE UTF-32BE]) do |example, enc|
      check_example(:unicode, enc, *example)
    end
  end

  def test_case_fold_and_properties
    ["ß", "ẞ", "SS", "ſſ", "İ", "i\u0307", "ﬃ", "FFI", "Σςσ", "ΐ", "ι\u0308\u0301", "[ῗ]", "[a-zß]", "[\u00b2\u00ad]",
     '\p{XPosixPunct}', '\p{Age=5.2}', '\p{In_No_Block}', '\p{Grapheme_Cluster_Break=Extend}'].each do |pattern|
      a, b = compile_both(pattern, Regexp::IGNORECASE)
      assert_kind_of(Hash, a, pattern)
      assert_equal(a, b, pattern)
    end
    assert_match(/\A(?:ßİﬃ)+\z/i, "SSi\u0307ffißİFFI")
    assert_match(/\A(?u:\w)+\z/, "字e\u0307")
    assert_equal(%w[漢字 漢], "漢字42漢".scan(/\p{Han}+/))
    assert_equal(%w[42], "漢字42漢".scan(/\P{Han}+/))
    assert_equal(%w[12 3], "α12a3".scan(/[^a\p{Greek}]+/))
  end

  def test_folded_literal_loops
    assert_match(/\A(?:ÉΣЖ)+\z/i, "éςж" * 20_000)
    assert_not_match(/\A(?:ÉΣЖ)+\z/i, "éςж" * 20_000 + "é")
    assert_equal("éςж", /\A((?:ÉΣЖ)*)ÉΣЖ\z/i.match("éςжÉΣЖ")[1])
    assert_match(/\A(?>x(?:ÉΣЖ)*)y\z/i, "xéςжy")
    assert_match(/\A(?:ÉΣЖ)*\z/i, "")
    assert_not_match(/\A(?:ÉΣЖ)+\z/i, "")
  end

  def test_unsupported_syntax
    RegexpCorpus::UNSUPPORTED.each do |dialect, patterns|
      patterns.product(ENCODINGS) do |source, enc|
        label = "#{dialect} #{enc} #{source.inspect}"
        onigmo, onigawara = compile_both(source.encode(enc), 0)
        assert_equal(:error, onigawara.first, label)
        assert_equal(onigmo, onigawara, label)
      end
    end
  end

  def test_onigawara_pattern_limit
    source = '#' + ' ' * ((4 << 20) - 1)
    assert_kind_of(Hash, Bug::Regexp.compile_info(:onigawara, source, Regexp::EXTENDED))
    error = Bug::Regexp.compile_info(:onigawara, source + ' ', Regexp::EXTENDED)
    assert_equal([:error, -226, "too big compiled program"], error)
    assert_kind_of(Hash, Bug::Regexp.compile_info(:onigawara, "ok"))
  end

  def test_compile_errors
    [
      "(", ")", "[", "a{2,1}", "(?<n>a)\\k<m>", "(?<=a*)", "\\g<x>", "(?<a>\\g<a>)",
      "[b-a]", "(?<n>a)(b)\\1", "\\p{Foo}", "a{100001}", "(?",
    ].each do |pat|
      onigmo, onigawara = compile_both(pat.dup.force_encoding("UTF-8"), 0)
      assert_equal(onigmo, onigawara, pat)
    end
  end

  def test_default_engine_without_option
    # Not through EnvUtil, which passes --regexp-engine of this process.
    out = IO.popen([EnvUtil.rubybin, "--disable=gems", "-e", 'print "éx".grapheme_clusters.size'],
                   err: [:child, :out], &:read)
    assert_equal("2", out)
  end

  def test_warnings
    ["[aa]", "[a-z&&a-z]", "a**", "\\y", "[\\w-a]"].each do |pat|
      src = pat.dup.force_encoding("UTF-8")
      warning_of = ->(engine) { EnvUtil.verbose_warning { Bug::Regexp.compile_info(engine, src) } }
      assert_equal(warning_of[:onigmo], warning_of[:onigawara], pat)
    end
  end
end
