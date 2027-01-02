# frozen_string_literal: false
require 'test/unit'
require_relative 'regexp_corpus'

# Compare patterns from the Ruby suite and other regexp dialects.
class TestRegexpEngines < Test::Unit::TestCase
  SOURCES = %w[
    test_regexp.rb test_m17n.rb test_m17n_comb.rb test_string.rb test_unicode_escape.rb
  ].map { |f| File.join(__dir__, f) } + Dir.glob(File.join(__dir__, "enc", "*.rb"))

  ENCODINGS = %w[UTF-8 US-ASCII ASCII-8BIT EUC-JP Windows-31J UTF-16LE].map { |e| Encoding.find(e) }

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
    [:onigmo, :onigawara].map { |engine| Bug::Regexp.compile_info(engine, src, opts) }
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

  def test_other_multibyte_encodings
    strings = ["本日", "ソ\\表A", "a日本 ソb\n表", "ーー1日x", "aあA ああ\nい"].flat_map { |s| [s, s * 20, s * 70 + "末"] }
    sources = [
      "日", "表|ソ", ".日", "(.)\\1", "[^日a]+b", "[あソ]*A", "\\w+ ", "\\W+\\w", "(?:ソ|a).*表", "(?<=日).", "(?<!本)日", "\\b.", "^.", ".$", "(.+?)ソ",
      "(?m:.){3,5}\\z", "(?>[日本]+|a)[^\\n]", "(?=.*末)[^ソ]", "(\\w)(?:.*\\1)+", "(?:あ|い)*末\\z", "\\\\表", "A\\z", "(?i:a)あ", "[[:word:]]{2}\\s", "(?:日|[^日])*?末",
    ]
    sources.product(strings) do |source, string|
      # Each character is at the same place in all of them.
      expected = Regexp.new(source).then { |re| 3.times.map { string.enum_for(:scan, re).map { $~.offset(0) } } }.uniq
      assert_equal(1, expected.size)
      %w[EUC-JP Windows-31J GB18030 CP51932].each do |enc|
        re = Regexp.new(source.encode(enc))
        found = 3.times.map { string.encode(enc).enum_for(:scan, re).map { $~.offset(0) } }.uniq
        assert_equal(expected, found, [enc, source, string[0, 20]].inspect)
      end
    end
  end

  def test_utf8_from_the_middle_of_a_character
    require 'strscan'
    string = "日本ab\n"
    { /.+/ => 7, /[^b]*/ => 6, /\W+a/ => 6, /(.)(?!\1)/ => 1, /(?:.|b)*?b/ => 7, /[日本]/ => nil, /本/ => nil }.each do |re, length|
      scanner = StringScanner.new(string)
      100.times do
        scanner.pos = 1
        assert_equal(length, scanner.match?(re), re.inspect)
      end
    end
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

  def test_empty_times_of_loops
    [
      ['^(?:\n|(?:aa|[ab])*?)*$', "baabababcca\nbaaaaaba\nab\nbababaaaabbba", 12...37],
      ['(a|b)\1?[ab\n]*?(?=(?:(?:a?b?)*?c?)*?$)c', "aaaabaabbaaaabcb", 0...15],
      ['(a|b)\1?[ab\n]*?(?!(?:(?:a|(?:ab|b)*?)*?c?)*$)c', "\ncaaaaabcabaaaabcbacbaaaababacabbaabaaaa", nil],
    ].each do |source, string, range|
      re = Regexp.new(source)
      90.times do
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), source)
      end
    end
  end

  def test_groups_that_refer_to_each_other
    offsets = ->(m) { m && (0...m.size).map { |i| m.begin(i) && [m.begin(i), m.end(i)] } }
    {
      # What the calls count is not what the loops around them do.
      '\A(?<a>(?:x\g<b>?){3}z|q)(?<b>(?:y\g<a>?){2}w){0}\z' => {
        "xxxz" => [[0, 4], [0, 4], nil], "xyxxxzywxxz" => [[0, 11], [0, 11], [1, 8]],
        "xyxyywxxzywxxz" => [[0, 14], [0, 14], [1, 11]], "xyxxxzyxxxzwxxz" => [[0, 15], [0, 15], [1, 12]],
        "xyxxzywxxz" => nil, "xyxxxzywxz" => nil, "xyxxxzyxxxzyxxxzwxxz" => nil,
      },
      '\A(?<a>\((?:\d\g<a>?,?){2,3}?\))\z' => {
        "(1(2,3),4)" => [[0, 10], [0, 10]], "(1(2,3)4(5,6,7))" => [[0, 16], [0, 16]],
        "(1(2)3)" => nil, "(1,2,3,4)" => nil, "(1(2,3,4,5)6)" => nil,
      },
      '\A(?<a>\[(?:\w?\g<a>?)*\])\z' => { "[]" => [[0, 2], [0, 2]], "[a[b]c[]]" => [[0, 9], [0, 9]], "[[a]" => nil },
      '(?<a>x|\((?<b>\w)\g<a>\k<b>\))' => {
        "(axa)" => [[0, 5], [0, 5], [1, 2]], "(a(bxb)a)" => [[2, 7], [2, 7], [3, 4]], "(a(bxb)b)" => [[0, 9], [0, 9], [3, 4]],
      },
      '\A(?<n>a)?(?<n>b)?(?<n>c)?-\k<n>\z' => {
        "abc-c" => [[0, 5], [0, 1], [1, 2], [2, 3]], "abc-b" => [[0, 5], [0, 1], [1, 2], [2, 3]],
        "ab-a" => [[0, 4], [0, 1], [1, 2], nil], "a-a" => [[0, 3], [0, 1], nil, nil], "a-b" => nil, "-a" => nil, "-" => nil,
      },
      '\A(?i:(?<n>a)?(?<n>b)?-\k<n>)\z' => { "AB-b" => [[0, 4], [0, 1], [1, 2]], "aB-A" => [[0, 4], [0, 1], [1, 2]], "-a" => nil },
      '(a\1?){3}' => { "aaaa" => [[0, 3], [2, 3]] },
      '\A(?:(a|b\1|c\1?))+\z' => { "acaca" => [[0, 5], [4, 5]], "acb" => nil, "cc" => [[0, 2], [1, 2]] },
      '\A((?(1)a|b)c?)+\z' => { "bcbc" => [[0, 4], [2, 4]], "bb" => [[0, 2], [1, 2]], "bcac" => nil },
    }.each do |source, list|
      re = Regexp.new(source)
      # Not only before there is a faster way for a regexp that is used often.
      60.times do
        list.each do |string, expected|
          assert_equal(expected, offsets[re.match(string)], [source, string].inspect)
          assert_equal(!expected.nil?, re.match?(string), [source, string].inspect)
        end
      end
    end
  end

  # A loop is at its end after a time that took nothing, when the groups are as
  # they were before that or before an empty time right before it.
  def test_empty_times_of_loops_with_groups
    omit "Onigmo does not go by that" unless EnvUtil.current_regexp_engine == "onigawara"
    {
      '\A(?:(a??)(?:xyz)?b?){12,}\z' => ["bb", [[0, 2], [2, 2]]],
      '(?:(?=(a))()|b)*' => ["a", [[0, 0], [0, 1], [0, 0]]],
      '(((()|.){3}))\z' => ["c", [[0, 1], [0, 1], [0, 1], [0, 1], [0, 0]]],
      '(?:(()|b|())|a)*\z' => ["a", [[0, 1], [1, 1], [1, 1], [0, 0]]],
      '(?:(a)??(()|$|()))*\z' => ["\na", [[1, 2], [1, 2], [2, 2], [2, 2], [1, 1]]],
      '(|.?){,2}a' => ["ba", [[0, 2], [0, 1]]],
      '((a??()*)){3}\z' => ["a", [[0, 1], [0, 1], [0, 1], [1, 1]]],
      '(?:(a?)|(b?)|(c?))*x\z' => ["abcbax", [[0, 6], [5, 5], [3, 4], [2, 3]]],
      '(?:(?=\1?(.))()|c)*' => ["abaab", [[0, 0], [0, 1], [0, 0]]],
      '(?:(?=\1?(.))())*b' => ["abaab", [[1, 2], [1, 2], [1, 1]]],
      '(?=(?>b?(?:\1|)){2}(.)b)*' => ["abaab", [[0, 0], [3, 4]]],
      # As there are so many groups, they are not tried one by one.
      '(?:(a?)|(b?)|(c?)|(d?)|(e?)|(f?)|(g?)|(h?)|(i?))*(?<!i)\z' => ["abcdefghi" * 9, nil],
    }.each do |source, (string, expected)|
      re = Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10))
      60.times do
        m = re.match(string)
        assert_equal(expected, m && (0...m.size).map { |i| m.begin(i) && [m.begin(i), m.end(i)] }, source)
        assert_equal(!expected.nil?, re.match?(string), source)
      end
    end
  end

  def test_empty_times_of_loops_before_atomic_groups
    {
      '(y?)(?:a?b?)*(?>(?:a?b?)*)c\1' => ["aab-c", 4...5],
      '(y?)(?:a?|b)*(?>(?:a?|b)*)c\1' => ["aab-c", 4...5],
      '(.)(?:a?|b)*(?>(?:a?|b)*)\1' => ["xaab-b-", 4...7],
      '(.)(?:a?|b)*(?=(?:a?|b)*)\1' => ["xaab-b-", 1...3],
    }.each do |source, (string, range)|
      re = Regexp.new(source)
      60.times do
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), source)
      end
    end
  end

  def test_deep_calls_of_groups
    n = 3000
    {
      '\A(?<p>\((?:a|\g<p>)*\))\z' => [["(" * n + "a" + ")" * n, 0...2 * n + 1], ["(" * n + "a" + ")" * (n - 1), nil]],
      '\A(?<p>x\g<p>?y)z' => [["x" * n + "y" * n + "z", 0...2 * n + 1], ["x" * n + "y" * (n - 1) + "z", nil]],
      '(?<p>a(?:\g<p>|b)c)\k<p>' => [["aabccaabcc", 0...10], ["aabccabc", nil]],
    }.each do |source, list|
      re = Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10))
      list.each do |string, range|
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), source)
      end
    end
  end

  def test_deep_loops
    counted = "(?:" * 7 + "a" + "b?){1,2}" * 7
    stars = (1..12).inject("a") { |re, i| "(?:#{re}|#{(97 + i).chr})*" }
    {
      "\\A#{counted}\\z" => [["a" * 100, 0...100], ["ab" * 9 + "b", 0...19], ["b", nil]],
      "\\A#{counted}c" => [["ab" * 3 + "bbc", 0...9]],
      "\\A#{stars}\\z" => [["abcdefghijklma" * 9, 0...126]],
      "\\A#{stars}z" => [["abc" * 3 + "z", 0...10], ["abcy", nil]],
    }.each do |source, list|
      re = Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10))
      60.times do
        list.each do |string, range|
          m = re.match(string)
          assert_equal(range, m && (m.begin(0)...m.end(0)), source)
        end
      end
    end
  end

  def test_references_with_a_level
    palindrome = '\A(?<a>|.|(?:(?<b>.)\g<a>\k<b+0>))\z'
    {
      palindrome => [["reviver", [[0, 7], [0, 7], [2, 3]]], ["revolver", nil], ["\u3042\u3044\u3044\u3042", [[0, 4], [0, 4], [1, 2]]]],
      "(?i)#{palindrome}" => [["RevIver", [[0, 7], [0, 7], [2, 3]]]],
      '(?<a>(?<b>.)(?:\g<a>|)\k<b-0>)' => [["xabba", [[1, 5], [1, 5], [2, 3]]]],
      '\A(?<a>(?<b>a|b)\g<a>?\k<b+0>)c' => [["abbac", [[0, 5], [0, 4], [1, 2]]], ["abbc", nil]],
      '\A(?<a>x(?<b>.)(?:\g<a>\k<b+1>)?)\z' => [["xaxbb", [[0, 5], [0, 5], [3, 4]]], ["xaxba", nil]],
    }.each do |source, list|
      re = Regexp.new(source)
      list.each do |string, expected|
        m = re.match(string)
        assert_equal(expected, m && (0...m.size).map { |i| [m.begin(i), m.end(i)] }, source)
      end
    end
  end

  def test_absent_operators
    {
      '/\*(?~\*/)\*/' => ["a /* b * / c */ d */", 2...15],
      '\A(?~ab)\z' => ["aaab", nil],
      '\A(?~ab)c' => ["baaac", 0...5],
      '(?~ab)b' => ["xxabab", 0...4],
      '(?~(?~b)c)' => ["abcb", 0...2],
      '(?~\bあ)' => ["いあ あい", 0...3],
      '"(?~(?<!\\\\)")"' => ['x "a\"b" "c"', 2...8],
      '(?~b)(?<=a)' => ["xabab", 0...2],
      '(.)(?~\1)' => ["abcabc", 0...3],
      '<(?<t>\w+)>(?~</?\w+>)</\k<t+0>>' => ["<b>x</i></b><i>y</i>", 12...20],
    }.each do |source, (string, range)|
      re = Regexp.new(source)
      60.times do
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), source)
      end
    end
  end

  def test_deep_absent_operators
    search = proc do |n|
      re = Regexp.new('(?<n>x(?~\g<n>|y))', timeout: EnvUtil.apply_timeout_scale(10))
      re.match?("x" * n)
    rescue RegexpError => e
      assert_operator(n, :>, 10)
      assert_include(e.message, "match-stack limit over")
      true
    end
    [10, 1000, 100_000].each do |n|
      assert_equal(true, search.call(n))
      assert_equal(true, Thread.new(n, &search).value)
      assert_equal(true, Fiber.new(&search).resume(n))
    end
  end

  # However its pattern can match from a place, an absent operator stops before
  # the nearest end of that, and what the groups in there match is not kept.
  def test_absent_operators_before_the_nearest_end
    omit "Onigmo does not go by that" unless EnvUtil.current_regexp_engine == "onigawara"
    {
      '(?~a+)' => ["xaax", [[0, 1]]],
      '(?~a.*)' => ["xabcd", [[0, 1]]],
      '(?~ab|a)' => ["xab", [[0, 1]]],
      '(?~(a)b)' => ["xaab", [[0, 3], nil]],
      '(?~$)' => ["ab\ncd", [[0, 1]]],
      '(?~a*)' => ["xaa", nil],
      '(?~)' => ["ab", nil],
    }.each do |source, (string, expected)|
      re = Regexp.new(source)
      60.times do
        m = re.match(string)
        assert_equal(expected, m && (0...m.size).map { |i| m.begin(i) && [m.begin(i), m.end(i)] }, source)
      end
    end
  end

  def test_lookbehinds_without_case
    {
      '(?<=ss)x' => ["\u00e9 x SSx", 6...7],
      '(?<!ss)x' => ["\u00e9ssx sx", 6...7],
      '(?<=first )name' => ["\u00e9 Name, First Name", 14...18],
      '(?<=a|st|ffi)n+' => ["\u00e9nn OFFINN", 8...10],
      '(?<=x(?:ss|st))\w' => ["\u00e9sta xSTa", 8...9],
      '(?<=\g<a>)x(?<a>st){0}' => ["\u00e9x STx", 5...6],
      '(?=(?<=(ss))a)\w+' => ["\u00e9a SSab", 5...7],
    }.each do |source, (string, range)|
      re = Regexp.new(source, Regexp::IGNORECASE)
      60.times do
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), source)
      end
      assert_no_match(re, "\u00e9" * 20)
    end
  end
  # What these have more of than 8 or 16 bits can count: branches, operations,
  # classes, times, groups, and bytes of a text.
  def test_large_patterns
    pad = "- " * 2000
    words = (0...9000).map { |i| "k#{i}#{"xyz"[i % 3]}" }
    classes = (0...300).map { |i| "[#{(0x3041 + i).chr("UTF-8")}#{(97 + i % 20).chr}]" }
    chars = (0...300).map { |i| (0x3041 + i).chr("UTF-8") }.join
    text = "abcdefghij" * 7000
    # Onigmo takes long for some, and the same each time.
    times = EnvUtil.current_regexp_engine == "onigawara" ? 3 : 1
    {
      words.join("|") => [["#{pad}k9000x k8999z", 4007...4013], [pad + "k8999y", nil]],
      "(?:[ab]c|[ab]d)" * 2000 + "e" => [["x" + "acbd" * 1000 + "e", 1...4002], ["acbd" * 1000 + "f", nil]],
      classes.join => [["zz#{chars}zz", 2...302], [pad + chars.chop, nil]],
      classes.map { |c| "#{c}#{c}1" }.join("|") => [["#{pad}#{chars[-1]}t1", 4000...4003], [pad + "ab1", nil]],
      classes.join("?") + "?(?:.|\\n)(?:[\u4e00\u4e01]|z)" => [["\nz", 0...2], ["#{chars}\n\u4e01", 0...302], ["\n\n", nil]],
      "\\A(?:a|bc){70000}\\z" => [["a" * 69999 + "bc", 0...70001], ["a" * 70001, nil]],
      "\\Aa{2,70000}?(?:b|c)" => [["a" * 70000 + "b", 0...70001], ["a" * 70001 + "b", nil]],
      "(?<=a{66000})b" => [["a" * 66000 + "b", 66000...66001], ["a" * 65999 + "b", nil]],
      text + "x?" + text => [["-" + text + "x" + text, 1...140002], [text + "xx" + text, nil]],
      "(?i)" + text => [["-" + text.swapcase, 1...70001], [text.chop, nil]],
      "(?:a?b?)*c?" * 6000 + "x" => [["ab" * 2000 + "x", 0...4001], ["ab" * 2000, nil]],
      (0...600).map { |i| "(?<g#{i}>a?)\\k<g#{i}>" }.join + "b" => [["a" * 1200 + "b", 0...1201], ["a" * 300, nil]],
      "(?=" + "(?:a|b)?" * 1500 + "x)" => [["ab" * 700 + "x", 0...0], ["ab" * 700, nil]],
    }.each do |source, list|
      re = Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10))
      times.times do
        list.each do |string, range|
          m = re.match(string)
          assert_equal(range, m && (m.begin(0)...m.end(0)), source[0, 60])
        end
      end
    end
  end

  def test_long_matches_with_lookarounds_and_atomic_groups
    n = 2000
    long = "ab" * n
    {
      '(?:(?>(?:a|b)+)c|[ab])*\z' => [[long, 0...2 * n], [long + "c", 0...2 * n + 1], ["c" + long + "d", 2 * n + 2...2 * n + 2]],
      '\A(?:(?=(?:a|ab)*c)a|(?!(?:a|ab)*c)[ab])*c?\z' => [[long, 0...2 * n], [long + "c", 0...2 * n + 1], [long + "cc", nil]],
      '\A(?:(?=.*c)[ab]|(?>a*?b)|a)*\z' => [[long, 0...2 * n], [long + "a", 0...2 * n + 1], [long + "c", nil]],
      '(?:(?>(?:[a-c]\n*[ab]*)*)[ab])*(?:(?>(?:c*|.)+?c)(?:a|ab))*\z' => [["cba\n\na\nbaa" * 50, 500...500], ["caca", 0...4]],
      '(?:(?>(?:(?:b?|c)*?|b)+?d)?[ab])*\z' => [["b" * n, 0...n], ["bd" * n, 2 * n...2 * n], ["bd" * n + "b", 0...2 * n + 1]],
      '(?:a|[^(]*?)*s(.)(?:t|\k<1>)\z' => [[long + "s" * 3, 0...2 * n + 3], ["ab" * 3 + "sxy", nil]],
      '\A(?:(?:a|b?){1,3}?)*c' => [[long, nil], [long + "c", 0...2 * n + 1]],
    }.each do |source, list|
      re = Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10))
      list.each do |string, range|
        m = re.match(string)
        assert_equal(range, m && (m.begin(0)...m.end(0)), [source, string[-10..]].inspect)
        assert_equal(!range.nil?, re.match?(string), source)
      end
    end
  end

  def test_groups_in_each_other_over_long_strings
    [10, 200, 1000].each do |n|
      {
        '(?>\w*\w)*+b' => "ab" * n + "-",
        '(?>(?>.*.)*)b' => "ab" * n + "c",
        '(?>(?>\w*\w-?)*)b' => "ab-" * n + ";",
        '(?=(?>\w*\w-?)*+b)' => "ab-" * n + ";",
        # These need more characters than there are between here and the end.
        '(?=(?:(?>(?:a\w*)*)?b*?a)a{1,3}.)a{1,2}\z' => "a" * n,
        '(?=(?=(?>(?>[ab]{2,})*|a?)*[ab]{1,3}..*)a*+)a\z' => "a" * n,
      }.each do |source, string|
        assert_nil(Regexp.new(source, timeout: EnvUtil.apply_timeout_scale(10)).match(string), "#{source} #{n}")
      end
    end
  end

  def test_timeout_over_many_starts
    re = Regexp.new('(.)(?:\1|.){7}\b', timeout: 0.01)
    assert_raise(Regexp::TimeoutError) { re.match?("a" * 300_000) }
  end

  def test_match_without_captures
    {
      %w[a b c d é] => [
        /(?:(a)|(b)|c)*d/, /\A(?:([ab])|(cd))+(d)?\z/, /\A(?=(a+))(?:a|(b))+(?!(c))/, /((a)|b(c)?)*?(d)(?<=(b|c)d)/,
        /(?>(a+)|(b))c/, /\A(a|ab)(c|bcd)(d*)\z/, /((a|b)*c){2,3}(d)/, /(?:(a)|(é)|[bc])+\z/, /(a*)*(b+)c/,
      ],
      %w[if else elsif end x] => [/\A(if|else|elsif|end)(x*)\z/, /(?:(if)|(else)|elsif|(end))(x)(end|else)/],
      %w[1 23 , . x] => [/(\d{1,3}(?:,\d{3})*)(\.\d+)?x/, /\A(\d+)\.(\d+)(?:,(.+))?\z/, /(\d+)(,)?(?:x|(\.))\z/],
    }.each do |parts, regexps|
      strings = (0..5).flat_map { |n| parts.repeated_permutation(n).map(&:join) }.uniq
      regexps.each do |re|
        strings.each { |str| assert_equal(!re.match(str).nil?, re.match?(str), [re, str].inspect) }
      end
    end
  end

  def test_loops_over_the_same_characters
    {
      ["a", " ", "="] => ['(\s*)=?\s*a', '\s*(=*)\s*\z', '\s*(?:=\s*)*(\s*a)?$', '(?:\s*=?\s*a)+\z', '\s+=?\s*a', '\s{1,2}=?\s*a', '\s*(?==)?\s*a'],
      ["a", "!", " "] => ['.*\b.* ', '.*\B.*a', '.*(a?).*!', '(.*)(?<=!).*a', '.*?!?.*a', '(?>.*a|.).*!', '(.*)(?:(?=a).*|!) '],
      ["a", "é", "b"] => ['[a-zé]*b?[a-zé]*é', '(\w*)a?\w*\b', '[aé]*(b*)[aé]*b', '(?:[aé]*b?[aé]*)+é\z'],
    }.each do |parts, sources|
      strings = (0..6).flat_map { |n| parts.repeated_permutation(n).map(&:join) }
      sources.each do |source|
        # The reference keeps every way to match.
        re, plain = Regexp.new(source), Regexp.new("()\\1#{source}")
        strings.each { |str| assert_equal(plain.match(str)&.offset(0), re.match(str)&.offset(0), [re, str].inspect) }
      end
    end
  end

  def test_bytes_that_follow_each_other
    {
      /(?:\{.*?\}|\b\S+?)\[\S+?\]/ => [" [a] b[ ] c[d ]", "x[1]"],
      /^([^ ]*\s*[^ ]* [^ ]*) ([^ ]*) ([^ :\[]*)(?:\[(\d+)\])?: (.*)$/ => ["aaa bbb ccc\n", "a b c d: e"],
      /(\w+)\s*=\s*"([^"]*)";/ => ["key = 'value'; key \"value\" ", "key = \"value\";"],
      /(\d+)[a-z]*-(\d+)[a-z]*-(\d+)x/ => ["12ab-34cd ", "1-2-3x"],
      /\p{Hiragana}+[^、]*、[^。]*。/ => ["あい。うえ ", "あ、い。"],
      /^(?>(?:b|[a-c])*?;)c/ => ["bcba b;b ", ";c"],
      /(?:=(?:(?>[ab]*)c)*?c)+;/ => ["=abab;c ", "=c;"],
    }.each do |re, (miss, hit)|
      [1, 7, 40].each do |n|
        text = miss * n
        3.times do
          assert_nil(re.match(text), [re, n].inspect)
          assert_not_match(re, text)
          assert_equal(n, ("#{text}\n#{hit}\n" * n).scan(re).size, [re, n].inspect)
        end
      end
    end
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

  def test_first_and_last_places
    ["", "x" * 5000].each do |more|
      str = "#{more}ab\nab"
      assert_equal([0, more.size + 2, nil], [0, more.size + 2, more.size + 5].map { |i| str.index(/.*b/m, i) })
      assert_equal([0, nil], [0, more.size + 4].map { |i| str.index(/.+b/m, i) })
      assert_equal("bbx", "#{more}abbx"[/(b.*|.*b)\1x/m])
      assert_equal("bbx", "abbx#{more}"[/(.*)\1x/m][-3..])
      assert_equal("b\nab", str[/(?=b).*b/m])
      assert_equal("ab\nab", "#{more} ab\nab"[/(?<= ).*b/m])
      assert_equal(["ab"], "ababc#{more}".scan(/(?:x){0}\Aab/))
      assert_equal(["ac"], "acbc#{more}".scan(/(?:\Aa|\Ab)c/))
      assert_equal([0, nil], ["bc", "abc"].map { |s| (s + more).index(/(?:\Aa|\Ab)c/) })
      assert_equal(["ab"], str.scan(/(?:ab|b)\z/))
      assert_equal(more.size + 1, "#{more}a\n".index(/\n\z/))
      assert_equal(more.size, "#{more}a\n".index(/a(?:\z|\Z)/))
      assert_equal(more.size + 1, "#{more}abk".index(/b((\u212a)+)+\z/i))
      assert_equal(more.size + 1, "#{more}abk".index(/b(?:(\u212a)\g<1>?)\z/i))
      assert_equal(more.size + 1, "#{more}abba".index(/(b)\1?a\z/))
      assert_equal(2, "bab#{more}".index(/(?~ab)\z/))
      assert_equal(more.size + 2, "#{more}ab\u00e9".index(/(?:\u00e9|c)?\z/))
      assert_equal(more.size + 1, "#{more}a\u3042b".index(/[^b]b\z/))
      assert_equal([[0, 1], [more.size + 3, more.size + 4]], "%#{more}a;;".then { |s| [s.match(/\A%|;\z/), s.match(/\A%|;\z/, 1)].map { |m| m.offset(0) } })
      assert_equal("#{more}a;\n", ";#{more}a;;\n".gsub(/\A;|;\Z/, ""))
      assert_equal(["\u3042", "\u3044"], "\u3042#{more}\u3042\u3044\u3044".scan(/\A\u3042|\u3044\z/))
      assert_equal(more.size + 1, "a#{more}xyz".index(/\A(?:b|c)|(?:yz|xyz)\z/))
    end
  end

  def test_match_p_in_loop
    patterns = [
      /a.*/, /a+/, /\w+\b/, /a{2,5}/, /a{2,}b?/, /(?:a|bc)*/, /b(?:a|c+)?/, /(?:ab?){2,}/, /(?:ab*){3}/, /b(?:a*)*c*/, /x?(a)?b*?/, /c(?:ab){1,3}/,
      /a(?=b+)/, /a(?=b.*)c*/, /(?=a+b)a/, /(?=(?=ab*)a)ab*/, /(?>a|ab)c*/, /(?>ab+)b?/, /(?>a|ab)c/, /a\Kb*/, /(?<=a)b*/, /a(?!b+)c*/, /(?<!a)b+\z/,
      /\w\w*|\wb/, /^ab\z|b?(?=[^a])|^x\z/, /(a)(\1)*/, /(?<x>a\g<x>?b)c*/, /(a)?(?(1)b+|c+)/, /b(?~ab)/, /(?:a|b+$)+/, /\n?a++/, /(?:a??b?)+c/, /[^a]+/, /あ+/, /(?:あ|b)*c/, /\R+/,
    ]
    strings = ["", "a", "b", "c", "ab", "ba", "aab", "abab", "abcc", "cab", "bcbca", "aaaaaaa", "b\na", "\r\n", "\u3042\u3042c", "x" * 99, "#{"x" * 99}abab"]
    patterns.each do |re|
      expected = strings.map { |str| !re.match(str).nil? }
      30.times { assert_equal(expected, strings.map { |str| re.match?(str) }, re.inspect) }
      [Encoding::EUC_JP, Encoding::UTF_16LE].each do |enc|
        other = Regexp.new(re.source.encode(enc), re.options)
        3.times { assert_equal(expected, strings.map { |str| other.match?(str.encode(enc)) }, other.inspect) }
      end
    end
  end

  def test_match_p_with_loop_at_start
    patterns = [
      /a*b/, /a+b/, /a*?b/, /a+?b/, /a*+b/, /a++b/, /a*+ab/, /(?>a*)ab/, /a{2,3}b/, /a{2,}b/, /a?c/, /a??c/, /(?:ab)*c/, /(?:ab)*?c/, /(?:ab)+c/, /(?:ab)??c/,
      /(?:ab)?+c/, /(?:|ab)c/, /(?:a|bc)*c/, /(?:a*b|b*a)c/, /a*c|b*a\z/, /(?:a*c)+/, /(?:a*b){2}/, /(?:a*b){2,}c/, /(?:a*c?){2}b/, /(?:a*b?)*c/, /a*b*c*\z/, /a*\b/, /a*\Bb/,
      /a*(?<=b)c/, /a*(?<=aa)b/, /a*(?=b)/, /(?=a*c)b/, /a*^b/, /a*\n^b/, /a*$/, /a+$/, /a*\Ab/, /\Aa*b/, /\Ga*b/, /a*\Gb/, /(a*)b\1/, /(a)*c\1/, /(a)?(?(1)b|c)/, /(a*)b/,
      /(?<x>a*b\g<x>?)c/, /a*(?<x>b|a\g<x>c)/, /.*b/, /.*b/m, /(?:.*a|.*b)c/m, /(?>.*a|.*b)c/m, /.+c/m, /(?~c)b/, /a*(?~c)b/, /a*\Kb/, /(?i:a*B)/, /あ*b/, /[^b]*c/, /\w*\W/, /\R*b/, /\X*b/,
      /a*|c/, /(?:a*|c)b/, /(?:(?:a|b)?c)?b/, /(?:(?:a*b)?c)*a/, /a*(?:b|(?:c|a)*)b\z/, /(?!a)a*b/, /(?:a*(?!b))*c/,
    ]
    strings = ["", *%w[a b c ab ba bb ac aab aaab abab abc abcab cab bcbca aaaaaaa caab], "a\nb", "aa\n", "a\n\nab", "\u3042\u3042b", "あc", "x" * 99, "a" * 99, "#{"a" * 99}b"]
    patterns.each do |re|
      places = strings.flat_map { |str| (0..[str.size, 4].min).map { |i| [str, i] } }
      expected = places.map { |str, i| !re.match(str, i).nil? }
      10.times { assert_equal(expected, places.map { |str, i| re.match?(str, i) }, re.inspect) }
    end
  end

  # What needs no stack has a plan that runs in another way after some matches.
  def test_match_that_never_goes_back
    require 'strscan'
    patterns = [
      /[a-c]\w*/, /(\w+)=(\w*)/, /(?:\s+|#.*$)*/, /(?:\s+|#.*$)*x/, /(?:\s|(#).*)*$/, /(?i:foo|bar)\b/, /(?i:foo)(\d?)/, /(?i:ß)x?/, /"((?:[^"\\]|\\.)*)"/, /-?\d+(?:\.\d+)?/,
      /(?:é|a)+\z/, /[^a-z\s]+/, /\d{2,3}-/, /x|\Gb/, /(?:,|\Gb)c/, /\G\s*(\w)/, /^\s*(\w+)/, /$(.)/m, /\n?$/, /\Afoo (\w+)/, /\A(?:ab|cd)?e/, /(a)|(b)|c/, /(?:(a)|(b)|c)*x/,
      /\b\w/, /\B/, /\s?\z/, /on|once|ab(?:c|d)x/, /(?:on|é|ab)\b/, /(?<!a)b+/,
    ]
    strings = ["", "foo = bar", "foo=12", "FOO1 bar", "# x\n  # y\nx", " \n#a", "STRASSE ß", '"a\\"b" "c', "-12.5-123-", "aéa", "bc,c", "xbbc\n", "a\n\n", "foo été", "once on abdx", "cabx", "é" * 40]
    places = strings.flat_map { |str| (0..str.size).map { |i| [str, i] } }
    patterns.each do |re|
      match = -> { places.map { |str, i| m = re.match(str, i) and [m.begin(0), *m.captures, m.end(0)] } }
      expected = match.()
      there = places.zip(expected).map { |(str, i), (at, *captures, to)| at == i ? [str[i...to].bytesize, *captures] : nil }
      10.times do
        assert_equal(expected, match.(), re.inspect)
        found = places.map do |str, i|
          scanner = StringScanner.new(str, fixed_anchor: true)
          scanner.pos = str[0, i].bytesize
          size = scanner.skip(re) and [size, *scanner.captures]
        end
        assert_equal(there, found, re.inspect)
      end
    end
  end

  def test_search_in_strings_of_each_length
    patterns = {
      /&/ => ["&"], /^&/ => ["&", "\n&", "\n"], /&\S/ => ["&", "&x"], /[*{\[?]/ => ["*", "[", "?"], /[&;]\d{2}/ => ["&1", ";12"], /\n$/ => ["\n", "\nx"], /;$/ => [";", ";\n"],
      /_[x-z]/ => ["_", "_y", "y_"], /"(\w*)" x/ => ['"', '""', '"" x'], /^\s*;/ => [";", "\n;", "\n  ;", "\n"], /xy|zq|&;/ => ["x", "xy", "zq", "&;"], /(?i:xy|zq|wv|kp)/ => ["X", "xY", "WV"],
      /(?:x|yy|zx|xz)q$/i => ["xq", "YYq", "q\n"], /[\u3042\u3044]\u3042?/ => ["\u3042", "\u3044\u3042", "\u3046"], /\b(?:xa|yb|zc)\b/ => [" xa ", "yb", "-zc-"], /x{3}/ => ["xx", "xxx", "xxxx"],
      /^[^=]+;/ => [";", "=;", "=\n;", "a;"], /(?:\w+,)+\w+;/ => [",", ";", ",;", ",a;"], /^(.+)(#|&|;;)([^#&;]+)$/ => ["#", ";", ";;", "&\n"], /\A;|[,;]z\z/ => [";", ",z", ";z\n"],
    }
    patterns.each do |re, parts|
      at = /\G#{re}/
      strings = [0, 1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 18, 24, 31, 33, 50, 65].flat_map do |n|
        ["", *parts].product([0, 1, n / 2, n - 1, n].uniq.select { |i| i.between?(0, n) }).map { |part, i| ("a" * n).insert(i, part) }
      end
      expected = strings.map { |str| (0..str.size).find { |i| at.match?(str, i) } }
      3.times do
        assert_equal(expected, strings.map { |str| re =~ str }, re.inspect)
        assert_equal(expected.map { |i| !i.nil? }, strings.map { |str| re.match?(str) }, re.inspect)
        assert_equal(expected.map { |i| !i.nil? }, strings.map { |str| !str.scan(re).empty? }, re.inspect)
      end
    end
  end

  def test_words_with_the_same_start
    words = %W[a ab abc abcdefgh abcdefghi abcdefghijk abd b ba on once one a\0 é éa]
    strings = words.product(["", "x", "xx", "\0", "é", "abcdefgh"]).map(&:join) + ["", "x", "abcdefg", "abcdefgx", "o"]
    [words, words.reverse, words.rotate(4), words.sort_by { |w| [-w.size, w] }].each do |list|
      alone = /\A(?:#{list.join("|")})/
      whole = /\A(?:#{list.join("|")})(x?)\z/
      class_too = /\A(?:#{list.join("|")}|[a-c]+|(o)n)x/
      2.times do
        strings.each do |str|
          assert_equal(list.find { |w| str.start_with?(w) }, str[alone], [alone, str].inspect)
          rest = list.find { |w| str == w || str == w + "x" }
          assert_equal(rest && str.delete_prefix(rest), str[whole, 1], [whole, str].inspect)
          expected = [*list, str[/\A[a-c]+/], "on"].compact.find { |w| str.start_with?(w + "x") }
          assert_equal(expected && expected + "x", str[class_too], [class_too, str].inspect)
        end
      end
    end
  end

  def test_match_at_one_place
    require 'strscan'
    string = /"((?:[^"\\]|\\.)*)"/
    token = /(?:(\d+)|([a-z]+))(?=(,)|\z)/
    # It takes some matches until there is a plan, which gives up on the longest ones.
    [1, 3, 200, 600, 5000].each do |n|
      ["a", "é"].each do |c|
        run = c * n
        ss = StringScanner.new(%["#{run}\\"",12,ab,1x,"#{run}])
        100.times do
          ss.pos = 0
          assert_nil(ss.scan(token))
          assert_nil(ss[0])
          assert_equal(%["#{run}\\""], ss.scan(string))
          assert_equal(%[#{run}\\"], ss[1])
          assert_nil(ss.skip(string))
          assert_equal(1, ss.skip(/,/))
          assert_equal(["12", nil, ","], ss.scan(token) && ss.captures)
          assert_equal(1, ss.skip(/\s*,\s*/))
          assert_equal([nil, "ab", ","], ss.scan(token) && ss.captures)
          assert_equal([1, nil], [ss.skip(/,/), ss.skip(token)])
          assert_equal([2, 1], [ss.skip(/\w+/), ss.skip(/[,;]/)])
          assert_nil(ss.scan(string))
          assert_nil(ss.skip(/\z/))
          ss.terminate
          assert_equal([0, 0], [ss.skip(/\s*/), ss.skip(/\z/)])
          assert_nil(ss.skip(/[a-z]/))
        end
      end
    end
  end

  def test_match_at_one_place_in_other_encodings
    require 'strscan'
    word = /[a-z]+/
    ["ab é", "ab あ".encode("EUC-JP"), "ab \xff".b].each do |str|
      ss = StringScanner.new(str)
      100.times do
        ss.pos = 0
        assert_equal([2, nil, 1, nil], [ss.skip(word), ss.skip(word), ss.skip(/ /), ss.skip(word)])
      end
    end
    assert_raise(Encoding::CompatibilityError) { StringScanner.new("あ".encode("EUC-JP")).skip(/い/) }
    assert_raise(ArgumentError) { StringScanner.new("ab \xff").skip(word) }
    assert_raise(TypeError) { StringScanner.new("a").skip(Regexp.allocate) }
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

  def test_scan_with_some_long_matches
    long = "a" * 24 + "b"
    str = (long + "1" * 40 + long * 3 + "12") * 4
    expected = ([long] + ["1"] * 40 + [long] * 3 + ["1", "2"]) * 4
    re = /(?:a|aa)+?c|a*b|\d/
    assert_equal(expected, str.scan(re))
    assert_equal("2", $&)
    seen = []
    str.scan(re) { |s| seen << [s, $&, $~.begin(0)] }
    assert_equal(expected, seen.map(&:first))
    assert_equal(expected, seen.map { |_, s| s })
    assert_equal(str.size - 1, seen.last.last)
    assert_equal("." * expected.size, str.gsub(re, "."))
    assert_equal([long], (long + "c").scan(re))
    assert_equal(long, $&)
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
    out = IO.popen([EnvUtil.rubybin, "--disable=gems", "-e", 'print "e\u0301x".grapheme_clusters.size'],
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
