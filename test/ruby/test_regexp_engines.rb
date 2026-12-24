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

  def test_byte_spans_and_captures
    pattern = /\A([a-f]{2}):([0-7]+):([A-Z]+)\z/
    [1, 2, 115, 126, 127, 128, 150].each do |len|
      str = "be:" + "4" * len + ":AZ"
      assert_equal(["be", "4" * len, "AZ"], str.match(pattern).captures)
      assert_false(pattern.match?(str + "!"))
    end
    assert_equal([nil, "42"], "42".match(/\A(a){0}([0-9]+)\z/).captures)
    assert_equal(["ab", "def"], "35ab:def".match(/([a-z]+):([a-z]+)/).captures)
    assert_equal("abc", "abcc".match(/\A([a-c]+)c\z/)[1])
    assert_nil("09".match(/\A[0-3A-F]+\z/))
    str = +"046:y"
    matches = 3.times.map { str.match(/(\d+):(\w+)/) }
    str.clear
    assert_equal(3, matches.map(&:object_id).uniq.size)
    matches.each { |m| assert_equal("046:y", m.string) }
  end

  def test_optional_groups_and_alternatives
    route = %r{\A/posts(?:/([^/.?]+))?(?:\.([^/.?]+))?\z}
    assert_equal(["123", "json"], route.match("/posts/123.json").captures)
    assert_equal([nil, "json"], route.match("/posts.json").captures)
    assert_equal(["日本語", nil], route.match("/posts/日本語").captures)
    assert_nil(route.match("/posts/1/2"))
    assert_equal(["a", "b"], /\A(?:(a)b|(b))+?(?:c|\z)/.match("abb").captures)
    assert_equal([nil, "ac"], /\A(?:(a)b|(ac))\z/.match("ac").captures)
    assert_equal(["2", "text"], /\A(\d{1,3})\s*:\s*(.*?)\s*\z/.match("2 :  text \n").captures)
    assert_equal("b.c", /\A[^@]+@(.+)\.d\z/.match("a@b.c.d")[1])
    assert_equal("DELETE", /\A(?:GET|DELETE|HEAD)\b/.match("DELETE /")[0])
    assert_nil(/\A(?:GET|DELETE|HEAD)\b/.match("DELETED"))
    assert_equal("aab", /(?>a+)b/.match("aaacaab")[0])
    assert_nil(/\A(?>a+)ab/.match("aaab"))
    assert_equal(%w[k v], /(\w+)=(\w+)/.match("abc def k=v").captures)
    assert_equal(%w[é あ], /([éあ])-(\W|あ)\z/.match("x あ-é-あ").captures)
  end

  def test_long_scans
    str = %{the "quick \\"brown\\" fox" jumps 12ms, 3 min; } * 200
    assert_equal([%{"quick \\"brown\\" fox"}] * 200, str.scan(/"(?:[^"\\]|\\.)*"/))
    assert_equal(%w[quick brown fox] * 200, str.scan(/fox|brown|quick|slow/))
    assert_equal(%w[Fox] * 200, str.tr("f", "F").scan(/fox|cat/i))
    assert_equal(%w[12ms] * 200, str.scan(/\d+(?:ms|sec|min)/))
    assert_nil(/[a-z]+ing[0-9]/.match(str))
    assert_equal("あい\\\"う", /"((?:[^"\\]|\\.)*)"/.match(str.delete('"') + '"あい\"う"')[1])
    assert_equal(["ſ", "s"], "aſbs".scan(/s|t/i))
    [1022, 1023, 1024, 1025, 3000].each do |len|
      ["-" * len, "あ" * len].each do |pad|
        re = /apple|cherry|ab?|\bzoo|日本|\d(?:x|y)/
        %w[apple cherry a 日本 7y].each do |word|
          assert_equal([word] * 2, "#{pad}7#{pad} #{word} 日#{pad}#{word}".scan(re), "#{word} #{len}")
          assert_equal(len, "#{pad}#{word}" =~ re, "#{word} #{len}")
        end
        assert_equal(pad[0] == "-" ? len : nil, "#{pad}zoo" =~ re)
        assert_equal("K", "#{pad}K"[/ok|k|zebra/i])
        assert_equal("ß", "#{pad}ß"[/ss|zebra/i])
      end
    end
    %w[ISO-8859-1 Windows-1252 UTF-8].each do |enc|
      sharp = "ß".encode(enc)
      re = Regexp.new("(?:ss|zebra)x".encode(enc), Regexp::IGNORECASE)
      ["", "-" * 3000].each do |pad|
        assert_equal((sharp + "x").match?(re), (pad.encode(enc) + sharp + "x").match?(re), enc)
      end
    end
    # The failures of many starts, each within the bound, before a match.
    assert_equal(5000, ("a" * 5000 + "b") =~ /(?:a|b)(?:a|b)*c|b/)
  end

  def test_many_alternatives
    words = (0...400).map { |i| "k#{i}x" }
    re = /#{words.join("|")}|[#*0-9]\u{20e3}|[\u{1f300}-\u{1f64f}]|(?!b)[bc]z|(?<!a)[ぁ-ん]!|\d{2}-/
    hits = ["k0x", "k399x", "7\u{20e3}", "\u{1f64f}", "cz", "い!", "12-"]
    ["- ", "k1 ", "7", "ああ。", "b", "é\u{1f650}", "\u{20e3}"].product([0, 1, 700]) do |pad, n|
      pad *= n
      assert_nil(re.match(pad + "bz k400x a"))
      hits.each do |hit|
        assert_equal([pad.size, hit], [re =~ pad + hit, $&], "#{pad[0, 3]} #{n}")
      end
    end
    assert_nil(re.match("- " * 700 + "aい!"))
  end

  def test_multibyte_literals_and_classes
    assert_equal("abé", /abé/.match("-Baéabé .1")[0])
    assert_equal(3, "ああいうa" =~ /うa/)
    assert_equal("あい", /あ[い-う]/.match("ああい")[0])
    assert_nil(/\Aéabé[ab]\z/.match("éabé"))
    assert_equal("日本語", /\A(?:[^x]|x)*?(\p{Han}+)語?\z/.match("あ日本語")[1])
    assert_equal("K", /k/i.match("K")[0])
    assert_equal("aß", /ass/i.match("aß")[0])
  end

  def test_long_runs_with_backtracking
    [0, 1, 126, 127, 128, 1000, 1020, 1021, 1022, 1023, 1024, 1025, 1026, 5000].each do |len|
      ["a", "あ"].each do |c|
        run = c * len
        assert_equal([run, "1"], /\A(#{c}*)(\d)\z/.match(run + "1").captures, len)
        assert_nil(/\A(#{c}*)(\d)\z/.match(run + "x"), len)
        assert_equal([run, ".x"], /\A(.*)(\..)/.match(run + ".x" + c).captures, len)
        assert_equal(len, (run + "-x") =~ /-(?:y|x)/)
        assert_nil((run + "-z") =~ /#{c}+-(?:y|x)/)
      end
    end
  end

  def test_short_search_boundaries
    [0, 1, 63, 112, 123, 124, 125, 126, 127, 128, 200, 1024].each do |len|
      prefix = "-" * len
      s = prefix + "日本𠀀a!字:ab" * 20
      assert_equal(["日本𠀀", "字"] * 20, s.scan(/\p{Han}+/))
      words = ["日本𠀀a", "字"] + ["ab日本𠀀a", "字"] * 19 + ["ab"]
      assert_equal(words, s.scan(/(?u:\w+)/))
      assert_equal("ab", $&)
      assert_equal(words, s.scan(/\p{Alpha}+/))
      s = prefix + " e:y; p:foo; p:z! p:late; " * 20
      assert_equal(%w[foo late] * 20, s.scan(/(?<=p:)\w+(?=;)/))
      assert_equal("late", $&)
      assert_equal(["x" * len] + ["v"] * 40, ("x" * len + ";  v" * 40 + ";;").split(/;\s*/))
      assert_nil($~)
    end
    assert_equal(["1", "8" * 256, "3"], ("1:" + "8" * 256 + "-3").scan(/\d+/))
    assert_equal(["ab", "cd", "ef"], "ab,cd,ef".split(/,\s*/, 3))
    assert_equal(%w[ab , cd], "ab,cd".split(/(,)/))
  end

  def test_short_search_from_offset
    ["", "é"].each do |c|
      str = "#{c}ab12 ab34\ncd#{c}"
      n = c.size
      assert_equal([n + 5, "34"], [str.index(/ab(\d+)$/, 1 + n), $1])
      assert_equal(n + 6, str.index(/(?<=a)b/, 2 + n))
      assert_nil(str.index(/\Aab/, 1))
      assert_nil(str.index(/ab/, n + 6))
      assert_equal(n + 1, str.index(/[a-z]*\d/, n + 1))
      assert_equal(n + 10, str.index(/^/, n + 1))
      assert_equal(str.size, str.index(/\z/, 1))
      assert_equal(str.size, str.index(/x*\z/, str.size))
      assert_equal(n + 10, str.index(/[^\n]{2}#{c}\z/))
      assert_equal(["12", "34"], str.scan(/\d+/))
      assert_equal("#{c}<ab> <ab>\ncd#{c}", str.gsub(/([a-z]+)\d+/, '<\1>'))
      assert_equal(["#{c}ab12", "ab34\ncd#{c}"], str.split(/ /))
      assert_equal(true, str.match?(/B34/i, 3))
      assert_equal(false, str.match?(/b1|x/, n + 2))
      # A search that fails keeps nothing of its tries.
      assert_nil(/(a)(b)(5)/.match(str))
      assert_equal([nil, "3"], /(?:(a)b5|b(3))/.match(str).captures)
    end
    utf8 = /b\d/
    assert_equal([1, 2, 1], ["ab1", "éab1", "ab1"].map { |s| s =~ utf8 })
    assert_equal(1, "éb1".encode("EUC-JP", fallback: { "é" => "?" }) =~ utf8)
    assert_equal(1, "あb1".encode("EUC-JP") =~ utf8)
    assert_nil(/[あ-ん]/.match("ab1".encode("US-ASCII")))
    assert_raise(ArgumentError) { "\xffb1" =~ utf8 }
    assert_raise(Encoding::CompatibilityError) { "あ".encode("EUC-JP") =~ /い/ }
  end

  def test_lazy_loops_over_long_runs
    ["", "a", "é", "ab\n" * 3, "aé" * 50, "x" * 9000, "日本語" * 3000].each do |run|
      str = "#{run}<%= v %>#{run}"
      assert_equal([[run, "<%="], [" v %>#{run}", ""]], str.scan(/(.*?)(<%=|\z)/m).first(2))
      assert_equal([run, " v "], /\A(.*?)<%=(.*?)%>/m.match(str).captures)
      assert_equal(run.include?("\n") ? nil : 0, /\A.*?<%/ =~ str)
      assert_equal(run, "<#{run}>>"[/<(.*?)>/m, 1])
      assert_equal("#{run}<", "<#{run}<>"[/<(.*?)>/m, 1])
      assert_nil(/\A(.*?)<%#/m.match(str))
      assert_equal([run, "K"], /\A(.*?)(k)\z/im.match("#{run}K").captures)
    end
    erb = /(.*?)(^[ \t]*<%-|-%>\r?\n|-%>|<%%|%%>|<%=|<%#|<%|%>|\z)/m
    text = "x  y - < %\n" * 200
    assert_equal([["", "<%"], ["a", "%>"], [text, "  <%-"], ["b", "-%>\n"], ["#{text} ", "<%="], ["é", "%>"], ["", ""]],
                 "<%a%>#{text}  <%-b-%>\n#{text} <%=é%>".scan(erb))
    assert_equal(["#{text}a", "b"], /\A(.*?)\b(b)\b/m.match("#{text}a".sub(/a\z/, "a b")).then { |m| [m[1].chop, m[2]] })
    # A loop before a byte that it does not take gets atomic.
    ["", "x", "\n", "x y\n" * 100, " é" * 100].each do |run|
      assert_equal([run, "  \t<%"], /(.*?)(\t* +\t*<%|\z)/m.match("#{run}  \t<%").captures)
      assert_equal([run, ""], /(.*?)(\t* +\t*<%|\z)/m.match(run).captures)
      assert_equal([run, "aab"], /(.*?)((?>a+)b|(?>c*)d)/m.match("#{run}aab").captures)
      assert_equal([run, "d"], /(.*?)((?>a+)b|(?>c*)d)/m.match("#{run}d").captures)
      assert_equal(["#{run}a", "cd"], /(.*?)((?>a+)b|(?>c*)d)/m.match("#{run}acd").captures)
      assert_nil(/(.*?)((?>a*)ab|(?>c+)cd)/m.match("#{run}aab#{run}ccd"))
    end
    # A lazy loop in an atomic group stops where the group can end.
    ["", "a", "ab" * 5, "ab" * 200, "é" * 100].each do |run|
      str = "#{run}ab"
      assert_nil(/\A(?>.*?)\z/m.match(str))
      assert_nil(/\A(?>(.*?))<%/m.match("#{str}<%"))
      assert_nil(/\A(?>(?>.*?)<|y)/m.match("#{str}<"))
      assert_nil(/\A(?>.*?(?>x|))</m.match("#{str}<"))
      assert_equal("<", "#{str}<"[/(?>.*?)</m])
      assert_equal("#{str}<", "#{str}<"[/(?>.*?<)/m])
      assert_equal(["#{str}", "<"], /\A(?>(.*?)((?>\s*)<))/m.match("#{str}<").captures)
      assert_equal(0, /\A(?>(?:[a-zé]|\d\d)*)\z/ =~ str)
      assert_nil(/\A(?>(?:[a-zé]|\d\d)*)[a-z]/ =~ str)
      assert_equal(["", nil], [/(?=(.*?))/m.match(str)[1], /\A(?=.*?)</m.match("#{str}<")])
    end
    # What follows can start at a byte and still fail there.
    assert_equal(["a<b<%c", "<%="], /(.*?)(<%=)/.match("a<b<%c<%=").captures)
    assert_equal(["éèê", "ë"], /([^x]*?)(ë)/.match("éèêë").captures)
  end

  def test_loops_of_alternatives_over_long_runs
    ["", "a", "é", "a b" * 5, "aé" * 50, "x" * 9000, "日本語" * 3000].each do |run|
      str = %(#{run}\\"#{run}\\\\)
      quoted = %(k="#{str}" "z)
      assert_equal(str, quoted[/"((?:[^"\\]|\\.)*)"/, 1])
      assert_equal(str, quoted[/"((?:\\.|[^"\\])*)"/, 1])
      assert_equal(%("#{str}" "), quoted[/"(?:\\"|[^"])*"/])
      assert_nil(/\A"(?:[^"\\]|\\.)*"/.match(%("#{run}\\")))
      assert_equal("#{run}%20#{run}", "#{run}%20#{run}%2"[/\A(?:[^%]|%\h\h)*/])
      # What follows can start where the loop goes on.
      assert_equal("#{run},,#{run}b", "#{run},,#{run}bb"[/\A((?:[^,]|,,)*)b\z/m, 1])
      assert_equal("/*#{run}* #{run}*/", "/*#{run}* #{run}*/ */"[%r{/\*(?:[^*]|\*[^/])*\*/}m])
    end
    assert_equal(["ab", "12"], /\A((?:[a-z]|_\d)*)(\d+)\z/.match("ab12").captures)
    assert_equal("é", "éa"[/\A(?:[é]|b)*/])
    assert_nil(/\A(?:[a-c]|dd)*\z/.match("abcd"))
  end

  def test_captures_of_long_runs
    ["a", "é", "日本"].each do |c|
      [1, 7, 8, 9, 1023, 1024, 1025, 8191, 8192, 8193, 20_000].each do |n|
        run = c * n
        assert_equal(run, "#{run}<b"[/\A([^<]*)/, 1])
        assert_equal([run, "<"], /\A([^<]*)(<|\z)/.match("#{run}<b").captures)
        assert_equal([run, "b"], /([^<]*)<(.)\z/.match("#{run}<b").captures)
        assert_equal([run, c], /\A(.*)(#{c})\z/.match(run + c).captures)
        assert_equal(["#{run}<#{run}", ""], /\A(.*)<(.*)\z/m.match("#{run}<#{run}<").captures)
        assert_nil(/\A([^<]*)>/.match("#{run}<"))
      end
    end
  end

  def test_match_position_anchor
    ["", "x" * 5000].each do |tail|
      str = "aab a#{tail}"
      assert_equal(["a", "a"], str.scan(/\Ga/))
      assert_equal(["a", "a", "b", " ", "a"], str.scan(/\G(?:[ab]| )/).first(5))
      assert_equal("--b a#{tail}", str.gsub(/\Ga/, "-"))
      assert_equal([1, nil, 4], [1, 2, 4].map { |i| str.index(/\Ga/, i) })
      assert_equal([1, 2, 2], [1, 2, 0].map { |i| str.index(i == 1 ? /\Ga|b/ : /\Gx|b/, i) })
      assert_equal([true, false], [1, 2].map { |i| str.match?(/\Ga/, i) })
      assert_equal([0, nil], [0, 1].map { |i| str.index(/\A\Ga/, i) })
      assert_equal(4, "éa ça#{tail}".index(/\G(a)/, 4))
      assert_nil("éa ça#{tail}".index(/\G(a)/, 3))
      assert_equal(["foo", "a b", "c"], "foo 'a b' c".scan(/\G\s*(?>([^\s']+)|'([^']*)')/).map { |a, b| a || b })
    end
  end

  def test_search_across_lengths
    # Up to 256 bytes one matcher does all, then another one goes on.
    ["", "é"].each do |c|
      [0, 1, 7, 8, 9, 62, 63, 64, 65, 66, 200, 255, 256, 257, 300, 4090, 5000].each do |n|
        str = "#{c}#{"-" * n}"
        size = str.size
        assert_equal(size, "#{str}exit" =~ /exit|quit/)
        assert_equal(size, "#{str}é1" =~ /[à-ÿ]\d/)
        assert_equal(size, "#{str}k=v" =~ /(\w)=/)
        assert_equal(size + 1, "#{str}\n1-" =~ /^\d/)
        assert_equal(size + 3, "#{str}-1\n12" =~ /^(\d+)/)
        assert_equal(size, "#{str}ab" =~ /ab\z/)
        assert_equal(size, "#{str}ab\n" =~ /(a|x)b\Z/)
        assert_equal(size, "#{str}" =~ /x*\z/)
        assert_equal([size], "#{str}ox".enum_for(:scan, /(b|f|)ox\z/).map { $~.begin(0) })
        assert_nil(/exit|quit/ =~ "#{str}exi")
        assert_nil(/^\d/ =~ "#{str}\n-1\n")
        assert_nil(/ab\z/ =~ "ab#{str}a")
        assert_nil(/\A-*x\z/ =~ "#{str}y")
        assert_nil(/\A.*^END$/m =~ "#{str}\nEN")
        assert_equal(["1", "2"], "1#{str}\n2#{str}\n-3".scan(/^\d/))
        assert_equal("#{str}\n<a>\n-b", "#{str}\na\n-b".gsub(/^([a-z])/, '<\1>'))
      end
    end
  end

  def test_class_runs_after_short_strings
    ["[[:word:]]+", "[[:alnum:]\\-_]+", "[^[:space:]]+", "\\p{Hiragana}+", "\\w+"].each do |src|
      re = Regexp.new(src)
      words = %w[スト éab あい x-1 ひらがな]
      expected = words.flat_map { |w| w.scan(re) }
      [1, 40, 300].each do |n|
        assert_equal(expected * n, ("\n   #{" " * 20}#{words.join(" " * 17)}" * n).scan(re))
        assert_equal(words[2][re], words[2][Regexp.new(src)])
      end
    end
  end

  def test_unicode_class_pages
    codes = (0..0x10000).step(256).flat_map do |base|
      [0, 63, 64, 127, 128, 191, 192, 255].map { |offset| base + offset }
    end.reject { |c| (0xd800..0xdfff).cover?(c) }
    str = codes.pack("U*")
    [/\p{Han}+/, /\p{Alpha}+/, /[a-z\u00ff-\u0101\u4000-\u7fff\u{10000}]+/].each do |re|
      expected = str.each_char.slice_when { |a, b| re.match?(a) != re.match?(b) }
                    .select { |run| re.match?(run.first) }.map(&:join)
      assert_equal(expected, str.scan(re), re.inspect)
    end
  end

  def test_gsub_keeps_each_match
    str = "red blue green " * 30
    seen = []
    result = str.gsub(/[a-z]+/) do |word|
      seen << $~
      /other/.match("other")
      word.upcase
    end
    assert_equal(str.upcase, result)
    assert_equal("green", $&)
    assert_equal(%w[red blue green] * 30, seen.map(&:to_s))
    assert_equal(90, seen.map(&:object_id).uniq.size)
    assert_equal((0...str.size).step(15).flat_map { |i| [i, i + 4, i + 9] }, seen.map { |m| m.begin(0) })
    assert_raise(RuntimeError) do
      str.gsub(/[a-z]+/) do |w|
        str.clear if w == "blue"
        w
      end
    end
  end

  def test_string_match_dispatch
    assert_equal("foo", "foo".match(/(foo)/) { |m| m[1] })
    assert_equal("foo", $1)
    assert_nil("foo".match(/bar/))
    assert_nil($~)
    subclass = Class.new(Regexp) do
      def match(str)
        str.upcase
      end
    end
    assert_equal("X", "x".match(subclass.new("y")))
    events = []
    trace = TracePoint.new(:c_call, :c_return) do |tp|
      events << tp.event if tp.defined_class == Regexp && tp.method_id == :match
    end
    trace.enable { "abc".match(/abc/) }
    assert_equal([:c_call, :c_return], events)
  end

  def test_word_boundary_transitions
    assert_equal(["!", "？"], "α!？β？".scan(/(?u:\b\W)/))
    assert_equal(["？"], "α!？β？".scan(/(?u:\B\W)/))
    assert_equal(["α", "漢"], "αβ!漢字".scan(/(?u:\b\w)/))
    assert_equal(["β", "字"], "αβ!漢字".scan(/(?u:\B\w)/))
    assert_equal(2, /(?u:\b\W)/.match("αβ!漢字", 1).begin(0))
    assert_match(/\A(?:éσж)+\z/i, "ÉΣЖ" * 100 + "éςж" * 100 + "éσЖ")
  end


  def test_prefix_and_alternation_compilation
    sources = ['pq(?:x|y)+\d{3}', 'xy[ab]{2}', 'pq(?:x|xy)+[a-z]', 'ab(?:x|y|z)*\D',
               'ab(?:x|yz|abc|bcdef){2,}', 'ab(?:0|1)?[^\s]', 'ab(?:|a|b)+', 'ab(?:x|y){2,8}',
               'xy(?:abc|abd)+', 'xy(?:x|y)+\d{0}', 'xy[0-9A-Z]+', 'xy\D{3}', 'abc123+z']
    sources.product([0, Regexp::IGNORECASE], ENCODINGS) do |source, flags, enc|
      a, b = compile_both(source.encode(enc), flags)
      assert_kind_of(Hash, a, source)
      assert_equal(a, b, [source, flags, enc].inspect)
    end
  end

  def test_unicode_class_union_and_fold_compilation
    sources = ['[\p{Greek}\p{Han}\p{Ll}]+', '[\p{Lu}\p{Ll}\p{Letter}]',
               '[\p{Arabic}\p{Alphabetic}&&\p{L}]', '[\p{ASCII}\p{Nd}]', '[^\p{L}\p{N}]']
    verbose, $VERBOSE = $VERBOSE, nil
    sources.each do |source|
      a, b = compile_both(source, 0)
      assert_kind_of(Hash, a, source)
      assert_equal(a, b, source)
    end
    %w[ÉΣЖİßﬃ ЯΣσİ ſsϒß FFIαΐ ÉÄ中Ä KİSS ﬀßİ ÉΣЖ𐐀 ẞΣŽЖ].each do |source|
      a, b = compile_both(source, Regexp::IGNORECASE)
      assert_kind_of(Hash, a, source)
      assert_equal(a, b, source)
    end
  ensure
    $VERBOSE = verbose
  end

  def test_lookbehind_candidates_and_greedy_suffixes
    assert_nil(/\A;\s*/.match("abc;  abc"))
    assert_equal("abc", /(?<=aba)(abc)(?=;)/.match("ababaabc;")[1])
    assert_equal("y", /(?<=a:)(\w+)(?=;)/.match("a:x!a:y;")[1])
    [7, 8, 9, 123, 124, 125, 126, 127, 128, 512].each do |len|
      first = "a" * len
      assert_equal(first, /(?<=p:)\w+(?=;)/.match("p:#{first};p:b;")[0])
      assert_equal(["a", "b"], ("a;" + " " * len + "b").split(/;\s*/))
      assert_equal("b", /(?<=p:)\w+\z/.match("p:#{first} p:b")[0])
    end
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
