# coding: US-ASCII
# frozen_string_literal: false
require 'test/unit'

class TestRegexp < Test::Unit::TestCase
  def setup
    @verbose = $VERBOSE
  end

  def teardown
    $VERBOSE = @verbose
  end

  def test_regexp_engine
    use_naraku = RbConfig::CONFIG["USE_NARAKU"] == "yes"
    assert_equal(use_naraku ? "naraku" : "onigmo", Ruby::REGEXP_ENGINE)
    assert_predicate(Ruby::REGEXP_ENGINE, :frozen?)
  end

  def test_has_NOENCODING
    assert Regexp::NOENCODING
    re = //n
    assert_equal Regexp::NOENCODING, re.options
  end

  def test_ruby_dev_999
    assert_match(/(?<=a).*b/, "aab")
    assert_match(/(?<=\u3042).*b/, "\u3042ab")
  end

  def test_ruby_core_27247
    assert_match(/(a){2}z/, "aaz")
  end

  def test_ruby_dev_24643
    assert_nothing_raised("[ruby-dev:24643]") {
      /(?:(?:[a]*[a])?b)*a*$/ =~ "aabaaca"
    }
  end

  def test_ruby_talk_116455
    assert_match(/^(\w{2,}).* ([A-Za-z\xa2\xc0-\xff]{2,}?)$/n, "Hallo Welt")
  end

  def test_ruby_dev_24887
    assert_equal("a".gsub(/a\Z/, ""), "")
  end

  def test_ruby_dev_31309
    assert_equal('Ruby', 'Ruby'.sub(/[^a-z]/i, '-'))
  end

  def test_premature_end_char_property
    ["\\p{",
     "\\p{".dup.force_encoding("UTF-8"),
     "\\p{".dup.force_encoding("US-ASCII")
    ].each do |string|
      assert_raise(RegexpError) do
        Regexp.new(string)
      end
    end
  end

  def test_char_property_name_with_large_code
    # GB18030 has codes of 0x80000000 and above, negative as int
    c = "\x81\x30\x90\x32".force_encoding("GB18030")
    ["\\p{#{c}lnum}", "\\p{A#{c}num}", "[[:#{c}lnum:]]"].each do |pattern|
      assert_raise(RegexpError) { Regexp.new(pattern) }
    end
    assert_match(Regexp.new("\\p{ALNUM}".encode("GB18030")), "a".encode("GB18030"))
  end

  def test_assert_normal_exit
    # moved from knownbug.  It caused core.
    Regexp.union("a", "a")
  end

  def test_to_s
    assert_equal '(?-mix:\x00)', Regexp.new("\0").to_s
    assert_equal "(?x-mi:a#comment\n)", /a#comment/x.to_s
    assert_equal "(?x-mi:a#comment\n)", /a#comment#{"\n"}/x.to_s
    assert_equal 'a', Regexp.new(/a#/x.to_s).match('a')[0]
    assert_equal '(?-mix:a#comment)', /(?-x:a#comment)/x.to_s

    str = "abcd\u3042"
    [:UTF_16BE, :UTF_16LE, :UTF_32BE, :UTF_32LE].each do |es|
      enc = Encoding.const_get(es)
      rs = Regexp.new(str.encode(enc)).to_s
      assert_equal("(?-mix:abcd\u3042)".encode(enc), rs)
      assert_equal(enc, rs.encoding)
    end
  end

  def test_to_s_comment_in_char_class
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_raise(RegexpError) { Regexp.new('(?:[](?#\x{7FFFFFFF})])') }
      return
    end
    re = EnvUtil.suppress_warning { Regexp.new('(?:[](?#\x{7FFFFFFF})])') }
    assert_equal('(?-mix:[](?#\x{7FFFFFFF})])', EnvUtil.suppress_warning { re.to_s })
  end

  def test_to_s_extended_comment_multibyte
    src = "\u8868#comment".encode(Encoding::Windows_31J)
    assert_equal "(?x-mi:\u8868#comment\n)".encode(src.encoding), Regexp.new(src, Regexp::EXTENDED).to_s
    assert_equal "(?x-mi:a#comment\nb)", Regexp.new("a#comment\nb", Regexp::EXTENDED).to_s
  end

  def test_to_s_extended_comment_nested
    assert_equal '(?x-mi:[a&&[b]#])', /[a&&[b]#]/x.to_s
    assert_equal '(?x-mi:\\c#foo)', Regexp.new('\\c#foo', Regexp::EXTENDED).to_s
    assert_equal "(?x-mi:a(?-x:#)(?x:b#comment\nc))", Regexp.new("a(?-x:#)(?x:b#comment\nc)", Regexp::EXTENDED).to_s
    assert_equal "(?-mix:a(?x:b#comment\nc))", Regexp.new("a(?x:b#comment\nc)").to_s
  end

  def test_to_s_character_type_options
    assert_equal "(?xa-mi:a#comment\n)", /(?ax)a#comment/.to_s
    assert_equal "(?xd-mi:a#comment\n)", /(?dx)a#comment/.to_s
    assert_equal "(?xu-mi:a#comment\n)", /(?ux)a#comment/.to_s
    assert_equal "(?a-mix:a#comment)", /(?a-x)a#comment/x.to_s
    assert_equal "(?d-mix:a#comment)", /(?d-x)a#comment/x.to_s
    assert_equal "(?u-mix:a#comment)", /(?u-x)a#comment/x.to_s
    assert_equal '(?u-mix:\\w+)', /(?adu)\w+/.to_s

    re = /(?a:foo)|[[:alpha:]]/
    assert_equal '(?-mix:(?a:foo)|[[:alpha:]])', re.to_s
    assert_match Regexp.new(re.to_s), "\u00e9"
  end

  def test_to_s_comment_in_interpolated_char_class
    part = /"(?:[a#b])"/
    assert_equal '(?-mix:a(?-mix:"(?:[a#b])"))', /a#{part}/.to_s
  end

  def test_to_s_escape_in_extended_comment
    src = "(?x)(?-x:\\p{Alpha}[])]#(\n)#\\u0081)".force_encoding(Encoding::Shift_JIS)
    re = EnvUtil.suppress_warning { Regexp.new(src) }
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_equal("(?-mix:\\p{Alpha}[])]#(\n)#\\u0081)", EnvUtil.suppress_warning { re.to_s })
    else
      assert_equal("(?-mix:".force_encoding(Encoding::Shift_JIS) + src + ")", EnvUtil.suppress_warning { re.to_s })
    end
  end

  def test_to_s_no_warning_from_trial_compilation
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      re = EnvUtil.suppress_warning { Regexp.new("(?:[]a])") }
      called = 0
      Warning.singleton_class.class_eval do
        define_method(:warn) {|*, **| called += 1; raise "warn" }
      end
      $VERBOSE = true
      assert_equal("(?-mix:[]a])", re.to_s)
      assert_equal(0, called)
      assert_equal(true, $VERBOSE)
    end;
  end

  def test_to_s_wide_char_looks_like_option_prefix
    [Encoding::UTF_16LE, Encoding::UTF_16BE].each do |enc|
      src = "(?mi:ab)".force_encoding(enc)
      assert_equal("(?-mix:".encode(enc) + src + ")".encode(enc), Regexp.new(src).to_s)
    end
  end

  def test_to_s_under_gc_compact_stress
    EnvUtil.under_gc_compact_stress do
      str = "abcd\u3042"
      [:UTF_16BE, :UTF_16LE, :UTF_32BE, :UTF_32LE].each do |es|
        enc = Encoding.const_get(es)
        rs = Regexp.new(str.encode(enc)).to_s
        assert_equal("(?-mix:abcd\u3042)".encode(enc), rs)
        assert_equal(enc, rs.encoding)
      end
    end
  end

  def test_to_s_extended_subexp
    re = /#\g#{"\n"}/x
    re = /#{re}/
    assert_warn('', '[ruby-core:82328] [Bug #13798]') {re.to_s}
  end

  def test_extended_comment_invalid_escape_bug_18294
    assert_separately([], <<-RUBY)
      re = / C:\\\\[a-z]{5} # e.g. C:\\users /x
      assert_match(re, 'C:\\users')
      assert_not_match(re, 'C:\\user')

      re = /
        foo  # \\M-ca
        bar
      /x
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /
        f[#o]o  # \\M-ca
        bar
      /x
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /
        f[[:alnum:]#]o  # \\M-ca
        bar
      /x
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /
        f(?# \\M-ca)oo  # \\M-ca
        bar
      /x
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /f(?# \\M-ca)oobar/
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /[-(?# fca)]oobar/
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')

      re = /f(?# ca\0\\M-ca)oobar/
      assert_match(re, 'foobar')
      assert_not_match(re, 'foobaz')
    RUBY

    assert_raise(SyntaxError) {eval "/\\users/x"}
    assert_raise(SyntaxError) {eval "/[\\users]/x"}
    assert_raise(SyntaxError) {eval "/(?<\\users)/x"}
    assert_raise(SyntaxError) {eval "/# \\users/"}
  end

  def test_extended_comment_invalid_unicode_escape_with_multibyte_characters
    ["\u3042", "\u00e9z", "\u{1f600}"].each do |content|
      source = "a # \\u{#{content}}\n"
      re = eval("/#{source}/x")
      assert_equal(source, re.source)
      assert_predicate(re.source, :valid_encoding?)
      assert_match(re, "a")
    end
  end

  def test_nonextended_section_of_extended_regexp_bug_19379
    assert_separately([], <<-'RUBY')
      re = /(?-x:#)/x
      assert_match(re, '#')
      assert_not_match(re, '-')

      re = /(?xi:#
      y)/
      assert_match(re, 'Y')
      assert_not_match(re, '-')

      re = /(?mix:#
      y)/
      assert_match(re, 'Y')
      assert_not_match(re, '-')

      re = /(?x-im:#
      y)/i
      assert_match(re, 'y')
      assert_not_match(re, 'Y')

      re = /(?-imx:(?xim:#
      y))/x
      assert_match(re, 'y')
      assert_not_match(re, '-')

      re = /(?x)#
      y/
      assert_match(re, 'y')
      assert_not_match(re, 'Y')

      re = /(?mx-i)#
      y/i
      assert_match(re, 'y')
      assert_not_match(re, 'Y')

      re = /(?-imx:(?xim:#
      (?-x)y#))/x
      assert_match(re, 'Y#')
      assert_not_match(re, '-#')

      re = /(?imx:#
      (?-xim:#(?im)#(?x)#
      )#
      (?x)#
      y)/
      assert_match(re, '###Y')
      assert_not_match(re, '###-')

      re = %r{#c-\w+/comment/[\w-]+}
      re = %r{https?://[^/]+#{re}}x
      assert_match(re, 'http://foo#c-x/comment/bar')
      assert_not_match(re, 'http://foo#cx/comment/bar')
    RUBY
  end

  def test_utf8_comment_in_usascii_extended_regexp_bug_19455
    enc = Ruby::REGEXP_ENGINE == "naraku" ? "US_ASCII" : "UTF_8"
    assert_separately([], <<-RUBY)
      assert_equal(Encoding::#{enc}, /(?#\u1000)/x.encoding)
      assert_equal(Encoding::#{enc}, /#\u1000/x.encoding)
    RUBY
  end

  def test_nonascii_comment_fixes_encoding
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_separately([], <<-'RUBY')
        re = Regexp.new(("(?#\x81\\)(?<a>)" * 3).b)
        assert_not_predicate(re, :fixed_encoding?)
        assert_match(re, "\x82\xA0".dup.force_encoding("Shift_JIS"))
        assert_equal([], re.names)

        latin1 = Encoding::ISO_8859_1
        assert_equal(Encoding::US_ASCII, Regexp.new("(?#\xE9)".dup.force_encoding(latin1)).encoding)
        assert_equal(Encoding::US_ASCII, Regexp.new("(?#\\\xE9)".dup.force_encoding(latin1)).encoding)
        assert_equal(Encoding::US_ASCII, Regexp.new("#\xE9".dup.force_encoding(latin1), Regexp::EXTENDED).encoding)
        assert_raise(RegexpError) { Regexp.new("\\u3042(?#\xE9)".dup.force_encoding(latin1)) }
      RUBY
      return
    end
    assert_separately([], <<-'RUBY')
      re = Regexp.new(("(?#\x81\\)(?<a>)" * 3).b)
      assert_raise(Encoding::CompatibilityError) { re.match("\x82\xA0".dup.force_encoding("Shift_JIS")) }
      assert_equal([], re.names)
      assert_predicate(re, :fixed_encoding?)
      assert_match(re, "x".encode("Shift_JIS"))

      latin1 = Encoding::ISO_8859_1
      assert_equal(latin1, Regexp.new("(?#\xE9)".dup.force_encoding(latin1)).encoding)
      assert_equal(latin1, Regexp.new("(?#\\\xE9)".dup.force_encoding(latin1)).encoding)
      assert_equal(latin1, Regexp.new("#\xE9".dup.force_encoding(latin1), Regexp::EXTENDED).encoding)
      assert_equal(Encoding::US_ASCII, Regexp.new("(?#abc)".dup.force_encoding(latin1)).encoding)
      assert_raise(RegexpError) { Regexp.new("\\u3042(?#\xE9)".dup.force_encoding(latin1)) }
    RUBY
  end

  def test_union
    assert_equal :ok, begin
      Regexp.union(
        "a",
        Regexp.new("\xc2\xa1".force_encoding("euc-jp")),
        Regexp.new("\xc2\xa1".force_encoding("utf-8")))
      :ng
    rescue ArgumentError
      :ok
    end
    re = Regexp.union(/\//, "")
    re2 = eval(re.inspect)
    assert_equal(re.to_s, re2.to_s)
    assert_equal(re.source, re2.source)
    assert_equal(re, re2)
  end

  def test_word_boundary
    assert_match(/\u3042\b /, "\u3042 ")
    assert_not_match(/\u3042\ba/, "\u3042a")
  end

  def test_word_boundary_after_empty_backref
    # An empty back reference used to leave the previous character pointing
    # at the current position, so \b and \B looked at the wrong character.
    assert_match(/(y?)a\1\b/, "a-")
    assert_not_match(/(y?)a\1\B/, "a-")
    assert_match(/(y?)a\1\b/i, "a-")
    assert_match(/(?<n>y?)(?<n>z?)a\k<n>\b/, "a-")
    assert_not_match(/(y?)a\1\b/, "ab")
    assert_match(/(y?)a\1\B/, "ab")
  end

  def test_named_capture
    m = /&(?<foo>.*?);/.match("aaa &amp; yyy")
    assert_equal("amp", m["foo"])
    assert_equal("amp", m[:foo])
    assert_equal(5, m.begin(:foo))
    assert_equal(8, m.end(:foo))
    assert_equal([5,8], m.offset(:foo))

    assert_equal("aaa [amp] yyy",
      "aaa &amp; yyy".sub(/&(?<foo>.*?);/, '[\k<foo>]'))

    assert_equal('#<MatchData "&amp; y" foo:"amp">',
      /&(?<foo>.*?); (y)/.match("aaa &amp; yyy").inspect)
    assert_equal('#<MatchData "&amp; y" 1:"amp" 2:"y">',
      /&(.*?); (y)/.match("aaa &amp; yyy").inspect)
    assert_equal('#<MatchData "&amp; y" foo:"amp" bar:"y">',
      /&(?<foo>.*?); (?<bar>y)/.match("aaa &amp; yyy").inspect)
    assert_equal('#<MatchData "&amp; y" foo:"amp" foo:"y">',
      /&(?<foo>.*?); (?<foo>y)/.match("aaa &amp; yyy").inspect)

    /(?<_id>[A-Za-z_]+)/ =~ "!abc"
    assert_not_nil(Regexp.last_match)
    assert_equal("abc", Regexp.last_match(1))
    assert_equal("abc", Regexp.last_match(:_id))

    /a/ =~ "b" # doesn't match.
    assert_equal(nil, Regexp.last_match)
    assert_equal(nil, Regexp.last_match(1))
    assert_equal(nil, Regexp.last_match(:foo))

    bug11825_name = "\u{5b9d 77f3}"
    bug11825_str = "\u{30eb 30d3 30fc}"
    bug11825_re = /(?<#{bug11825_name}>)#{bug11825_str}/

    assert_equal(["foo", "bar"], /(?<foo>.)(?<bar>.)/.names)
    assert_equal(["foo"], /(?<foo>.)(?<foo>.)/.names)
    assert_equal([], /(.)(.)/.names)
    assert_equal([bug11825_name], bug11825_re.names)

    assert_equal(["foo", "bar"], /(?<foo>.)(?<bar>.)/.match("ab").names)
    assert_equal(["foo"], /(?<foo>.)(?<foo>.)/.match("ab").names)
    assert_equal([], /(.)(.)/.match("ab").names)
    assert_equal([bug11825_name], bug11825_re.match(bug11825_str).names)

    assert_equal({"foo"=>[1], "bar"=>[2]},
                 /(?<foo>.)(?<bar>.)/.named_captures)
    assert_equal({"foo"=>[1, 2]},
                 /(?<foo>.)(?<foo>.)/.named_captures)
    assert_equal({}, /(.)(.)/.named_captures)

    assert_equal("a[b]c", "abc".sub(/(?<x>[bc])/, "[\\k<x>]"))

    assert_equal("o", "foo"[/(?<bar>o)/, "bar"])
    assert_equal("o", "foo"[/(?<@bar>o)/, "@bar"])
    assert_equal("o", "foo"[/(?<@bar>.)\g<@bar>\k<@bar>/, "@bar"])

    s = "foo"
    s[/(?<bar>o)/, "bar"] = "baz"
    assert_equal("fbazo", s)

    /.*/ =~ "abc"
    "a".sub("a", "")
    assert_raise(IndexError) {Regexp.last_match(:_id)}
  end

  def test_named_capture_with_nul
    bug9902 = '[ruby-dev:48275] [Bug #9902]'

    m = /(?<a>.*)/.match("foo")
    assert_raise(IndexError, bug9902) {m["a\0foo"]}
    assert_raise(IndexError, bug9902) {m["a\0foo".to_sym]}

    m = Regexp.new("(?<foo\0bar>.*)").match("xxx")
    assert_raise(IndexError, bug9902) {m["foo"]}
    assert_raise(IndexError, bug9902) {m["foo".to_sym]}
    assert_nothing_raised(IndexError, bug9902) {
      assert_equal("xxx", m["foo\0bar"], bug9902)
      assert_equal("xxx", m["foo\0bar".to_sym], bug9902)
    }
  end

  def test_named_capture_nonascii
    bug9903 = '[ruby-dev:48278] [Bug #9903]'

    key = "\xb1\xb2".force_encoding(Encoding::EUC_JP)
    m = /(?<#{key}>.*)/.match("xxx")
    assert_equal("xxx", m[key])
    assert_raise(IndexError, bug9903) {m[key.dup.force_encoding(Encoding::Shift_JIS)]}
  end

  def test_named_capture_names_in_encoding_of_regexp
    re = Regexp.new("(?<foo>a)".encode(Encoding::EUC_JP))
    assert_equal(Encoding::US_ASCII, re.encoding)
    assert_equal([Encoding::US_ASCII], re.names.map(&:encoding))
    m = re.match("xa".encode(Encoding::EUC_JP))
    assert_equal([Encoding::US_ASCII], m.names.map(&:encoding))
    assert_equal([Encoding::US_ASCII], m.named_captures.keys.map(&:encoding))
    assert_equal(Encoding::EUC_JP, m[:foo].encoding)
  end

  def test_match_data_named_captures
    assert_equal({'a' => '1', 'b' => '2', 'c' => nil}, /^(?<a>.)(?<b>.)(?<c>.)?/.match('12').named_captures)
    assert_equal({'a' => '1', 'b' => '2', 'c' => '3'}, /^(?<a>.)(?<b>.)(?<c>.)?/.match('123').named_captures)
    assert_equal({'a' => '1', 'b' => '2', 'c' => ''}, /^(?<a>.)(?<b>.)(?<c>.?)/.match('12').named_captures)

    assert_equal({a: '1', b: '2', c: ''}, /^(?<a>.)(?<b>.)(?<c>.?)/.match('12').named_captures(symbolize_names: true))
    assert_equal({'a' => '1', 'b' => '2', 'c' => ''}, /^(?<a>.)(?<b>.)(?<c>.?)/.match('12').named_captures(symbolize_names: false))

    assert_equal({'a' => 'x'}, /(?<a>x)|(?<a>y)/.match('x').named_captures)
    assert_equal({'a' => 'y'}, /(?<a>x)|(?<a>y)/.match('y').named_captures)

    assert_equal({'a' => '1', 'b' => '2'}, /^(.)(?<a>.)(?<b>.)/.match('012').named_captures)
    assert_equal({'a' => '2'}, /^(?<a>.)(?<a>.)/.match('12').named_captures)

    assert_equal({}, /^(.)/.match('123').named_captures)
  end

  def test_assign_named_capture
    assert_equal("a", eval('/(?<foo>.)/ =~ "a"; foo'))
    assert_equal(nil, eval('/(?<@foo>.)/ =~ "a"; defined?(@foo)'))
    assert_equal("a", eval('foo = 1; /(?<foo>.)/ =~ "a"; foo'))
    assert_equal("a", eval('1.times {|foo| /(?<foo>.)/ =~ "a"; break foo }'))
    assert_nothing_raised { eval('/(?<Foo>.)/ =~ "a"') }
    assert_nil(eval('/(?<Foo>.)/ =~ "a"; defined? Foo'))
  end

  def test_assign_named_capture_parse_y
    assert_in_out_err(%w[--parser=parse.y], <<~'RUBY', ["\"a\"", "\"b\"", "nil"], [])
      /(?<foo>.)(?<bar>.)(?<foo>.)?/ =~ "ab"
      p foo, bar
      p defined?(baz)
    RUBY
  end

  def test_assign_named_capture_to_reserved_word
    /(?<nil>.)/ =~ "a"
    assert_not_include(local_variables, :nil, "[ruby-dev:32675]")

    def (obj = Object.new).test(s, nil: :ng)
      /(?<nil>.)/ =~ s
      binding.local_variable_get(:nil)
    end
    assert_equal("b", obj.test("b"))

    tap do |nil: :ng|
      /(?<nil>.)/ =~ "c"
      assert_equal("c", binding.local_variable_get(:nil))
    end

    /(?<__ENCODING__>.)/ =~ "a"
    assert_not_include(local_variables, :__ENCODING__)

    def (obj = Object.new).test(s, __ENCODING__: :ng)
      /(?<__ENCODING__>.)/ =~ s
      binding.local_variable_get(:__ENCODING__)
    end
    assert_equal("b", obj.test("b"))

    tap do |__ENCODING__: :ng|
      /(?<__ENCODING__>.)/ =~ "c"
      assert_equal("c", binding.local_variable_get(:__ENCODING__))
    end
  end

  def test_assign_named_capture_to_const
    %W[C \u{1d402}].each do |name|
      assert_equal(:ok, Class.new.class_eval("#{name} = :ok; /(?<#{name}>.*)/ =~ 'ng'; #{name}"))
    end
  end

  def test_assign_named_capture_trace
    bug = '[ruby-core:79940] [Bug #13287]'
    assert_normal_exit("#{<<-"begin;"}\n#{<<-"end;"}", bug)
    begin;
      / (?<foo>.*)/ =~ "bar" &&
        true
    end;
  end

  def test_match_regexp
    r = /./
    m = r.match("a")
    assert_equal(r, m.regexp)
    re = /foo/
    assert_equal(re, re.match("foo").regexp)
  end

  def test_match_lambda_multithread
    bug17507 = "[ruby-core:101901]"
    str = "a-x-foo-bar-baz-z-b"

    worker = lambda do
      m = /foo-([A-Za-z0-9_\.]+)-baz/.match(str)
      assert_equal("bar", m[1], bug17507)

      # These two lines are needed to trigger the bug
      File.exist? "/tmp"
      str.gsub(/foo-bar-baz/, "foo-abc-baz")
    end

    def self. threaded_test(worker)
      6.times.map {Thread.new {10_000.times {worker.call}}}.each(&:join)
    end

    # The bug only occurs in a method calling a block/proc/lambda
    threaded_test(worker)
  end

  def test_source
    bug5484 = '[ruby-core:40364]'
    assert_equal('', //.source)
    assert_equal('\:', /\:/.source, bug5484)
    assert_equal(':', %r:\::.source, bug5484)
  end

  def test_source_escaped
    expected, result = "$*+.?^|".each_char.map {|c|
      [
        ["\\#{c}", "\\#{c}", 1],
        begin
          re = eval("%r#{c}\\#{c}#{c}", nil, __FILE__, __LINE__)
          t = eval("/\\#{c}/", nil, __FILE__, __LINE__).source
        rescue SyntaxError => e
          [e, t, nil]
        else
          [re.source, t, re =~ "a#{c}a"]
        end
      ]
    }.transpose
    assert_equal(expected, result)
  end

  def test_source_escaped_paren
    bug7610 = '[ruby-core:51088] [Bug #7610]'
    bug8133 = '[ruby-core:53578] [Bug #8133]'
    [
     ["(", ")", bug7610], ["[", "]", bug8133],
     ["{", "}", bug8133], ["<", ">", bug8133],
    ].each do |lparen, rparen, bug|
      s = "\\#{lparen}a\\#{rparen}"
      assert_equal(/#{s}/, eval("%r#{lparen}#{s}#{rparen}"), bug)
    end
  end

  def test_source_unescaped
    expected, result = "!\"#%&',-/:;=@_`~".each_char.map {|c|
      [
        ["#{c}", "\\#{c}", 1],
        begin
          re = eval("%r#{c}\\#{c}#{c}", nil, __FILE__, __LINE__)
          t = eval("%r{\\#{c}}", nil, __FILE__, __LINE__).source
        rescue SyntaxError => e
          [e, t, nil]
        else
          [re.source, t, re =~ "a#{c}a"]
        end
      ]
    }.transpose
    assert_equal(expected, result)
  end

  def test_inspect
    assert_equal('//', //.inspect)
    assert_equal('//i', //i.inspect)
    assert_equal('/\//i', /\//i.inspect)
    assert_equal('/\//i', %r"#{'/'}"i.inspect)
    assert_equal('/\/x/i', /\/x/i.inspect)
    assert_equal('/\x00/i', /#{"\0"}/i.inspect)
    assert_equal("/\n/i", /#{"\n"}/i.inspect)
    s = [0xf1, 0xf2, 0xf3].pack("C*")
    assert_equal('/\/\xF1\xF2\xF3/i', /\/#{s}/i.inspect)
  end

  def test_inspect_under_gc_compact_stress
    EnvUtil.under_gc_compact_stress do
      assert_equal('/(?-mix:\\/)|/', Regexp.union(/\//, "").inspect)
    end
  end

  def test_char_to_option
    assert_equal("BAR", "FOOBARBAZ"[/b../i])
    assert_equal("bar", "foobarbaz"[/  b  .  .  /x])
    assert_equal("bar\n", "foo\nbar\nbaz"[/b.../m])
    assert_raise(SyntaxError) { eval('//z') }
  end

  def test_char_to_option_kcode
    assert_equal("bar", "foobarbaz"[/b../s])
    assert_equal("bar", "foobarbaz"[/b../e])
    assert_equal("bar", "foobarbaz"[/b../u])
  end

  def test_to_s2
    assert_equal('(?-mix:foo)', /(?:foo)/.to_s)
    assert_equal('(?m-ix:foo)', /(?:foo)/m.to_s)
    assert_equal('(?mi-x:foo)', /(?:foo)/mi.to_s)
    assert_equal('(?mix:foo)', /(?:foo)/mix.to_s)
    assert_equal('(?m-ix:foo)', /(?m-ix:foo)/.to_s)
    assert_equal('(?mi-x:foo)', /(?mi-x:foo)/.to_s)
    assert_equal('(?mix:foo)', /(?mix:foo)/.to_s)
    assert_equal('(?mix:)', /(?mix)/.to_s)
    assert_equal('(?-mix:(?mix:foo) )', /(?mix:foo) /.to_s)
  end

  def test_casefold_p
    assert_equal(false, /a/.casefold?)
    assert_equal(true, /a/i.casefold?)
    assert_equal(false, /(?i:a)/.casefold?)
  end

  def test_options
    assert_equal(Regexp::IGNORECASE, /a/i.options)
    assert_equal(Regexp::EXTENDED, /a/x.options)
    assert_equal(Regexp::MULTILINE, /a/m.options)
  end

  def test_match_init_copy
    m = /foo/.match("foo")
    assert_equal(/foo/, m.dup.regexp)
    assert_raise(TypeError) do
      m.instance_eval { initialize_copy(nil) }
    end
    assert_equal([0, 3], m.offset(0))
    assert_equal(/foo/, m.dup.regexp)
  end

  def test_match_size
    m = /(.)(.)(\d+)(\d)/.match("THX1138.")
    assert_equal(5, m.size)
  end

  def test_match_offset_begin_end
    m = /(?<x>b..)/.match("foobarbaz")
    assert_equal([3, 6], m.offset("x"))
    assert_equal(3, m.begin("x"))
    assert_equal(6, m.end("x"))
    assert_raise(IndexError) { m.offset("y") }
    assert_raise(IndexError) { m.offset(2) }
    assert_raise(IndexError) { m.begin(2) }
    assert_raise(IndexError) { m.end(2) }

    m = /(?<x>q..)?/.match("foobarbaz")
    assert_equal([nil, nil], m.offset("x"))
    assert_equal(nil, m.begin("x"))
    assert_equal(nil, m.end("x"))

    m = /\A\u3042(.)(.)?(.)\z/.match("\u3042\u3043\u3044")
    assert_equal([1, 2], m.offset(1))
    assert_equal([nil, nil], m.offset(2))
    assert_equal([2, 3], m.offset(3))
  end

  # Character offsets of a shareable MatchData are computed lazily on first use.
  # Ractors racing on that first use read the cache before it was filled in and
  # got 0 instead of the offsets.
  def test_match_char_offset_shared_across_ractors
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      Warning[:experimental] = false
      re = /(x)(y)(z)(\u3044+)(q)?(nomatch)?/
      mk = ->(i) { re.match("\u3042" * (i % 7 + 1) + "xyz" + "\u3044" * 3 + "q") }
      def read(m) = [m.offset(1), m.offset(4), m.begin(5), m.end(0), m.match_length(4)]
      want = Ractor.make_shareable(Array.new(200) { |i| read(mk.(i)) })

      10.times do
        mds = Ractor.make_shareable(Array.new(200) { |i| mk.(i) })
        rs = Array.new(4) do
          Ractor.new(mds, want) do |mds, want|
            Ractor.receive
            mds.each_index.reject { |i| read(mds[i]) == want[i] }
          end
        end
        rs.each { |r| r.send(nil) }
        rs.each { |r| assert_equal([], r.value) }
        assert_equal(want[3], read(mds[3].dup))
      end
    end;
  end

  def test_match_byteoffset_begin_end
    m = /(?<x>b..)/.match("foobarbaz")
    assert_equal([3, 6], m.byteoffset("x"))
    assert_equal(3, m.begin("x"))
    assert_equal(6, m.end("x"))
    assert_raise(IndexError) { m.byteoffset("y") }
    assert_raise(IndexError) { m.byteoffset(2) }
    assert_raise(IndexError) { m.begin(2) }
    assert_raise(IndexError) { m.end(2) }
    assert_raise(IndexError) { m.bytebegin(2) }
    assert_raise(IndexError) { m.byteend(2) }

    m = /(?<x>q..)?/.match("foobarbaz")
    assert_equal([nil, nil], m.byteoffset("x"))
    assert_equal(nil, m.begin("x"))
    assert_equal(nil, m.end("x"))
    assert_equal(nil, m.bytebegin("x"))
    assert_equal(nil, m.byteend("x"))

    m = /\A\u3042(.)(.)?(.)\z/.match("\u3042\u3043\u3044")
    assert_equal([3, 6], m.byteoffset(1))
    assert_equal(3, m.bytebegin(1))
    assert_equal(6, m.byteend(1))
    assert_equal([nil, nil], m.byteoffset(2))
    assert_equal(nil, m.bytebegin(2))
    assert_equal(nil, m.byteend(2))
    assert_equal([6, 9], m.byteoffset(3))
    assert_equal(6, m.bytebegin(3))
    assert_equal(9, m.byteend(3))
  end

  def test_match_offset_reuse
    input = "abcdefgh"
    big = /(.)(.)(.)(.)(.)(.)(.)(.)/
    small = /(.)/
    big =~ input
    input.split(small, 2) { |s| Regexp.last_match.offset(1) if s.length == 1 }
    m = big.match(input)

    expected = [[0, 8], [0, 1], [1, 2], [2, 3], [3, 4], [4, 5], [5, 6], [6, 7], [7, 8]]
    assert_equal(expected, (0..8).map { |i| m.offset(i) })
  end

  def test_match_to_s
    m = /(?<x>b..)/.match("foobarbaz")
    assert_equal("bar", m.to_s)
  end

  def test_match_pre_post
    m = /(?<x>b..)/.match("foobarbaz")
    assert_equal("foo", m.pre_match)
    assert_equal("baz", m.post_match)
  end

  def test_match_array
    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal(["foobarbaz", "foo", "bar", "baz", nil], m.to_a)
  end

  def test_match_captures
    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal(["foo", "bar", "baz", nil], m.captures)
  end

  def test_match_aref
    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal("foobarbaz", m[0])
    assert_equal("foo", m[1])
    assert_equal("foo", m[-4])
    assert_nil(m[-1])
    assert_nil(m[-11])
    assert_nil(m[-11, 1])
    assert_nil(m[-11..1])
    assert_nil(m[5])
    assert_nil(m[9])
    assert_equal(["foo", "bar", "baz"], m[1..3])
    assert_equal(["foo", "bar", "baz"], m[1, 3])
    assert_equal([], m[3..1])
    assert_equal([], m[3, 0])
    assert_equal(nil, m[3, -1])
    assert_equal(nil, m[9, 1])
    assert_equal(["baz"], m[3, 1])
    assert_equal(["baz", nil], m[3, 5])
    assert_nil(m[5])
    assert_raise(IndexError) { m[:foo] }
    assert_raise(TypeError) { m[nil] }
    assert_equal(["baz", nil], m[-2, 3])

    require "rbconfig/sizeof"
    max = 2 ** (RbConfig::SIZEOF['rb_len_t'] * 8 - 1) - 1
    assert_equal(["foo", "bar", "baz", nil], m[1..max])
    assert_equal(["foo", "bar", "baz", nil], m[1, max])
    assert_equal(["baz", nil], m[-2, max])
  end

  def test_match_values_at
    idx = Object.new
    def idx.to_int; 2; end
    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal(["foo", "bar", "baz"], m.values_at(1, 2, 3))
    assert_equal(["foo", "bar", "baz"], m.values_at(1..3))
    assert_equal(["foo", "bar", "baz", nil, nil], m.values_at(1..5))
    assert_equal([], m.values_at(3..1))
    assert_equal([nil, nil, nil, nil, nil], m.values_at(5..9))
    assert_equal(["bar"], m.values_at(idx))
    assert_raise(RangeError){ m.values_at(-11..1) }
    assert_raise(TypeError){ m.values_at(nil) }

    m = /(?<a>\d+) *(?<op>[+\-*\/]) *(?<b>\d+)/.match("1 + 2")
    assert_equal(["1", "2", "+"], m.values_at(:a, 'b', :op))
    assert_equal(["+"], m.values_at(idx))
    assert_raise(TypeError){ m.values_at(nil) }
    assert_raise(IndexError){ m.values_at(:foo) }
  end

  def test_match_values_at_range_with_len_max_end
    require "rbconfig/sizeof"
    max = 2 ** (RbConfig::SIZEOF['rb_len_t'] * 8 - 1) - 1
    m = /(.)(.)/.match("ab")

    assert_raise(IndexError) { m.values_at(0..max) }
    # The length of the result must not overflow when the range is not
    # the first argument.
    assert_raise(IndexError) { m.values_at(0, 0..max) }
    assert_raise(IndexError) { m.values_at(0, 0...max) }
    # Same with a result that is not embedded.
    assert_raise(IndexError) { m.values_at(*([0] * 1000), 0..max) }
  end

  def test_match_string
    m = /(?<x>b..)/.match("foobarbaz")
    assert_equal("foobarbaz", m.string)
  end

  def test_match_matchsubstring
    m = /(.)(.)(\d+)(\d)(\w)?/.match("THX1138.")
    assert_equal("HX1138", m.match(0))
    assert_equal("8", m.match(4))
    assert_nil(m.match(5))

    m = /\A\u3042(.)(.)?(.)\z/.match("\u3042\u3043\u3044")
    assert_equal("\u3043", m.match(1))
    assert_nil(m.match(2))
    assert_equal("\u3044", m.match(3))

    m = /(?<foo>.)(?<n>[^aeiou])?(?<bar>.+)/.match("hoge\u3042")
    assert_equal("h", m.match(:foo))
    assert_nil(m.match(:n))
    assert_equal("oge\u3042", m.match(:bar))
  end

  def test_match_match_length
    m = /(.)(.)(\d+)(\d)(\w)?/.match("THX1138.")
    assert_equal(6, m.match_length(0))
    assert_equal(1, m.match_length(4))
    assert_nil(m.match_length(5))

    m = /\A\u3042(.)(.)?(.)\z/.match("\u3042\u3043\u3044")
    assert_equal(1, m.match_length(1))
    assert_nil(m.match_length(2))
    assert_equal(1, m.match_length(3))

    m = /(?<foo>.)(?<n>[^aeiou])?(?<bar>.+)/.match("hoge\u3042")
    assert_equal(1, m.match_length(:foo))
    assert_nil(m.match_length(:n))
    assert_equal(4, m.match_length(:bar))
  end

  def test_match_inspect
    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal('#<MatchData "foobarbaz" 1:"foo" 2:"bar" 3:"baz" 4:nil>', m.inspect)
  end

  def test_match_data_deconstruct
    m = /foo.+/.match("foobarbaz")
    assert_equal([], m.deconstruct)

    m = /(foo).+(baz)/.match("foobarbaz")
    assert_equal(["foo", "baz"], m.deconstruct)

    m = /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal(["foo", "bar", "baz", nil], m.deconstruct)
  end

  def test_match_data_deconstruct_keys
    m = /foo.+/.match("foobarbaz")
    assert_equal({}, m.deconstruct_keys([:a]))

    m = /(?<a>foo).+(?<b>baz)/.match("foobarbaz")
    assert_equal({a: "foo", b: "baz"}, m.deconstruct_keys(nil))
    assert_equal({a: "foo", b: "baz"}, m.deconstruct_keys([:a, :b]))
    assert_equal({b: "baz"}, m.deconstruct_keys([:b]))
    assert_equal({}, m.deconstruct_keys([:c, :a]))
    assert_equal({a: "foo"}, m.deconstruct_keys([:a, :c]))
    assert_equal({}, m.deconstruct_keys([:a, :b, :c]))

    assert_raise(TypeError) {
      m.deconstruct_keys(0)
    }

    assert_raise(TypeError) {
      m.deconstruct_keys(["a", "b"])
    }
  end

  def test_match_no_match_no_matchdata
    EnvUtil.without_gc do
      h = {}
      ObjectSpace.count_objects(h)
      prev_matches = h[:T_MATCH] || 0
      _md = /[A-Z]/.match('1') # no match
      ObjectSpace.count_objects(h)
      new_matches = h[:T_MATCH] || 0
      assert_equal prev_matches, new_matches, "Bug [#20104]"
    end
  end

  def test_initialize
    assert_raise(ArgumentError) { Regexp.new }
    assert_equal(/foo/, assert_warning(/ignored/) {Regexp.new(/foo/, Regexp::IGNORECASE)})
    assert_equal(/foo/, assert_no_warning(/ignored/) {Regexp.new(/foo/)})
    assert_equal(/foo/, assert_no_warning(/ignored/) {Regexp.new(/foo/, timeout: nil)})
    assert_equal(/foo/, Regexp.new(Regexp.new("foo")))

    arg_encoding_none = //n.options # ARG_ENCODING_NONE is implementation defined value

    assert_deprecated_warning('') do
      assert_equal(Encoding.find("US-ASCII"), Regexp.new("b..", Regexp::NOENCODING).encoding)
      assert_equal("bar", "foobarbaz"[Regexp.new("b..", Regexp::NOENCODING)])
      assert_equal(//, Regexp.new(""))
      assert_equal(//, Regexp.new("", timeout: 1))
      assert_equal(//n, Regexp.new("", Regexp::NOENCODING))
      assert_equal(//n, Regexp.new("", Regexp::NOENCODING, timeout: 1))

      assert_equal(arg_encoding_none, Regexp.new("", Regexp::NOENCODING).options)

      assert_nil(Regexp.new("").timeout)
      assert_equal(1.0, Regexp.new("", timeout: 1.0).timeout)
      assert_nil(Regexp.compile("").timeout)
      assert_equal(1.0, Regexp.compile("", timeout: 1.0).timeout)
    end

    assert_raise(RegexpError) { Regexp.new(")(") }
    assert_raise(RegexpError) { Regexp.new('[\\40000000000') }
    assert_raise(RegexpError) { Regexp.new('[\\600000000000.') }
    assert_raise(RegexpError) { Regexp.new("((?<v>))\\g<0>") }
  end

  def test_initialize_from_regex_memory_corruption
    assert_ruby_status([], <<-'end;')
      10_000.times { Regexp.new(Regexp.new("(?<name>)")) }
    end;
  end

  def test_initialize_in_warning_hook
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      $VERBOSE = true
      inner = error = re = freeze = nil
      Warning.singleton_class.class_eval do
        define_method(:warn) do |*, **|
          src, inner = inner, nil
          begin
            re.send(:initialize, src) if src
          rescue TypeError => error
          end
          re.freeze if freeze
        end
      end

      re = Regexp.allocate
      inner = "(?<n>a)(b)(c)[b-a]?x{2,3}" * 20
      re.send(:initialize, "(?<m>x)[]a](y)")
      assert_kind_of(TypeError, error)
      assert_equal("(?<m>x)[]a](y)", re.source)
      assert_equal(["x"], re.match("xay").captures)
      assert_equal(["m"], re.names)

      re = Regexp.allocate
      freeze = true
      re.send(:initialize, "(?<m>x)[]a](y)")
      assert_predicate(re, :frozen?)
      assert_equal("(?<m>x)[]a](y)", re.source)
      assert_equal(["m"], re.names)
    end;
  end

  def test_initialize_bool_warning
    assert_warning(/expected true or false as ignorecase/) do
      Regexp.new("foo", :i)
    end
  end

  def test_initialize_option
    assert_equal(//i, Regexp.new("", "i"))
    assert_equal(//m, Regexp.new("", "m"))
    assert_equal(//x, Regexp.new("", "x"))
    assert_equal(//imx, Regexp.new("", "imx"))
    assert_equal(//, Regexp.new("", ""))
    assert_equal(//imx, Regexp.new("", "mimix"))

    assert_raise(ArgumentError) { Regexp.new("", "e") }
    assert_raise(ArgumentError) { Regexp.new("", "n") }
    assert_raise(ArgumentError) { Regexp.new("", "s") }
    assert_raise(ArgumentError) { Regexp.new("", "u") }
    assert_raise(ArgumentError) { Regexp.new("", "o") }
    assert_raise(ArgumentError) { Regexp.new("", "j") }
    assert_raise(ArgumentError) { Regexp.new("", "xmen") }
  end

  def test_match_control_meta_escape
    assert_equal(0, /\c\xFF/ =~ "\c\xFF")
    assert_equal(0, /\c\M-\xFF/ =~ "\c\M-\xFF")
    assert_equal(0, /\C-\xFF/ =~ "\C-\xFF")
    assert_equal(0, /\C-\M-\xFF/ =~ "\C-\M-\xFF")
    assert_equal(0, /\M-\xFF/ =~ "\M-\xFF")
    assert_equal(0, /\M-\C-\xFF/ =~ "\M-\C-\xFF")
    assert_equal(0, /\M-\c\xFF/ =~ "\M-\c\xFF")

    assert_nil(/\c\xFE/ =~ "\c\xFF")
    assert_nil(/\c\M-\xFE/ =~ "\c\M-\xFF")
    assert_nil(/\C-\xFE/ =~ "\C-\xFF")
    assert_nil(/\C-\M-\xFE/ =~ "\C-\M-\xFF")
    assert_nil(/\M-\xFE/ =~ "\M-\xFF")
    assert_nil(/\M-\C-\xFE/ =~ "\M-\C-\xFF")
    assert_nil(/\M-\c\xFE/ =~ "\M-\c\xFF")
  end

  def test_unescape
    # Naraku compiles the pattern that the values join to, as Regexp.new does.
    escape_error = Ruby::REGEXP_ENGINE == "naraku" ? RegexpError : ArgumentError
    assert_raise(escape_error) { s = '\\'; /#{ s }/ }
    assert_equal(/\xFF/n, /#{ s="\\xFF" }/n)
    assert_equal(/\177/, (s = '\177'; /#{ s }/))
    assert_raise(escape_error) { s = '\u'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u{ ffffffff }'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u{ ffffff }'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u{ ffff X }'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u{ }'; /#{ s }/ }
    assert_equal("b", "abc"[(s = '\u{0062}'; /#{ s }/)])
    assert_equal("b", "abc"[(s = '\u0062'; /#{ s }/)])
    assert_raise(escape_error) { s = '\u0'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u000X'; /#{ s }/ }
    assert_raise(escape_error) { s = "\xff" + '\u3042'; /#{ s }/ }
    assert_raise(escape_error) { s = '\u3042' + [0xff].pack("C"); /#{ s }/ }
    assert_raise(SyntaxError) { s = ''; eval(%q(/\u#{ s }/)) }

    assert_equal(/a/, eval(%q(s="\u0061";/#{s}/n)))
    assert_raise(RegexpError) { s = "\u3042"; eval(%q(/#{s}/n)) }
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_raise(SyntaxError) { s = "\u0061"; eval(%q(/\u3042#{s}/n)) }
    else
      assert_raise(RegexpError) { s = "\u0061"; eval(%q(/\u3042#{s}/n)) }
    end
    join_error = Ruby::REGEXP_ENGINE == "naraku" ? Encoding::CompatibilityError : RegexpError
    assert_raise(join_error) { s1=[0xff].pack("C"); s2="\u3042"; eval(%q(/#{s1}#{s2}/)); [s1, s2] }

    assert_raise(escape_error) { s = '\x'; /#{ s }/ }

    assert_equal("\xe1", [0x00, 0xe1, 0xff].pack("C*")[/\M-a/])
    assert_equal("\xdc", [0x00, 0xdc, 0xff].pack("C*")[/\M-\\/])
    assert_equal("\x8a", [0x00, 0x8a, 0xff].pack("C*")[/\M-\n/])
    assert_equal("\x89", [0x00, 0x89, 0xff].pack("C*")[/\M-\t/])
    assert_equal("\x8d", [0x00, 0x8d, 0xff].pack("C*")[/\M-\r/])
    assert_equal("\x8c", [0x00, 0x8c, 0xff].pack("C*")[/\M-\f/])
    assert_equal("\x8b", [0x00, 0x8b, 0xff].pack("C*")[/\M-\v/])
    assert_equal("\x87", [0x00, 0x87, 0xff].pack("C*")[/\M-\a/])
    assert_equal("\x9b", [0x00, 0x9b, 0xff].pack("C*")[/\M-\e/])
    assert_equal("\x01", [0x00, 0x01, 0xff].pack("C*")[/\C-a/])

    assert_raise(escape_error) { s = '\M'; /#{ s }/ }
    assert_raise(escape_error) { s = '\M-\M-a'; /#{ s }/ }
    assert_raise(escape_error) { s = '\M-\\'; /#{ s }/ }

    assert_raise(escape_error) { s = '\C'; /#{ s }/ }
    assert_raise(escape_error) { s = '\c'; /#{ s }/ }
    assert_raise(escape_error) { s = '\C-\C-a'; /#{ s }/ }

    if Ruby::REGEXP_ENGINE == "naraku"
      assert_equal(Encoding::ASCII_8BIT, (s = '\M-\z'; /#{ s }/).encoding)
    else
      assert_raise(ArgumentError) { s = '\M-\z'; /#{ s }/ }
    end
    assert_raise(escape_error) { s = '\M-\777'; /#{ s }/ }

    assert_equal("\u3042\u3042", "\u3042\u3042"[(s = "\u3042" + %q(\xe3\x81\x82); /#{s}/)])
    assert_raise(escape_error) { s = "\u3042" + %q(\xe3); /#{s}/ }
    assert_raise(escape_error) { s = "\u3042" + %q(\xe3\xe3); /#{s}/ }
    assert_raise(escape_error) { s = '\u3042' + [0xff].pack("C"); /#{s}/ }

    assert_raise(SyntaxError) { eval("/\u3042/n") }

    s = ".........."
    5.times { s.sub!(".", "") }
    assert_equal(".....", s)

    assert_equal("\\\u{3042}", Regexp.new("\\\u{3042}").source)
  end

  def test_equal
    bug5484 = '[ruby-core:40364]'
    assert_equal(/abc/, /abc/)
    assert_not_equal(/abc/, /abc/m)
    assert_not_equal(/abc/, /abd/)
    assert_equal(/\/foo/, Regexp.new('/foo'), bug5484)
  end

  def test_match
    assert_nil(//.match(nil))
    assert_equal("abc", /.../.match(:abc)[0])
    assert_raise(TypeError) { /.../.match(Object.new)[0] }
    assert_equal("bc", /../.match('abc', 1)[0])
    assert_equal("bc", /../.match('abc', -2)[0])
    assert_nil(/../.match("abc", -4))
    assert_nil(/../.match("abc", 4))

    # use eval because only one warning is shown for the same regexp literal
    pat = eval('/../n')
    assert_equal('\x', assert_warning(/binary regexp/) {pat.match("\u3042" + '\x', 1)}[0])

    r = nil
    /.../.match("abc") {|m| r = m[0] }
    assert_equal("abc", r)

    $_ = "abc"; assert_equal(1, ~/bc/)
    $_ = "abc"; assert_nil(~/d/)
    $_ = nil; assert_nil(~/./)
  end

  def test_match_end_anchor_start_position
    s = "text\n\n\n"
    assert_nil(s.match(/\r?\n\r?\n\Z/, 6))
    assert_nil(s.match(/\r?\n\r?\n\z/, 6))
    assert_equal(4, s.match(/\r?\n\r?\n\Z/, 4).begin(0))
    assert_equal(["\n\n"], s.scan(/\r?\n\r?\n\Z/))
    assert_equal("text-\n", s.gsub(/\r?\n\r?\n\Z/, "-"))
  end

  def test_match_under_gc_compact_stress
    EnvUtil.under_gc_compact_stress do
      m = /(?<foo>.)(?<n>[^aeiou])?(?<bar>.+)/.match("hoge\u3042")
      assert_equal("h", m.match(:foo))
    end
  end

  def test_match_p
    /backref/ =~ 'backref'
    # must match here, but not in a separate method, e.g., assert_send,
    # to check if $~ is affected or not.
    assert_equal(false, //.match?(nil))
    assert_equal(true, //.match?(""))
    assert_equal(true, /.../.match?(:abc))
    assert_raise(TypeError) { /.../.match?(Object.new) }
    assert_equal(true, /b/.match?('abc'))
    assert_equal(true, /b/.match?('abc', 1))
    assert_equal(true, /../.match?('abc', 1))
    assert_equal(true, /../.match?('abc', -2))
    assert_equal(false, /../.match?("abc", -4))
    assert_equal(false, /../.match?("abc", 4))
    assert_equal(true, /../.match?("\u3042xx", 1))
    assert_equal(false, /../.match?("\u3042x", 1))
    assert_equal(true, /\z/.match?(""))
    assert_equal(true, /\z/.match?("abc"))
    assert_equal(true, /R.../.match?("Ruby"))
    assert_equal(false, /R.../.match?("Ruby", 1))
    assert_equal(false, /P.../.match?("Ruby"))
    assert_equal('backref', $&)
  end

  # Runs re.match?(s) in the current thread and the block in another thread
  # while the match is running. Since a thread switch happens only at the
  # timer interrupt, retries with a longer s if the match is too fast.
  def match_with_thread_in_match(re = /(\w)\1*\d/, n: 3000) # O(n^2) on the "a" run
    main = Thread.current
    t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    while true
      s = "a" * n + "-" * 10_000
      done = false
      busy = Thread::Queue.new
      th = Thread.new do
        Thread.pass until (in_match = main.backtrace.any? { it.include?("match?") }) || done
        busy << in_match
        yield s, main if in_match
      end
      th.report_on_exception = false
      begin
        result = re.match?(s)
      rescue Interrupt => e
        result = e
      ensure
        done = true
      end
      return s, result, th, n if busy.pop
      th.join
      if Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0 > 10
        omit "no thread switch in the match"
      end
      n *= 2
    end
  end

  def test_match_locks_string
    t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    n = 3000
    while true
      still_in_match = nil
      s, result, th, n = match_with_thread_in_match(n: n) do |str, main|
        str.replace("x")
        # A timer interrupt at vm_pop_frame() fires after rb_str_try_unlocktmp()
        # while Regexp#match? is still on main.backtrace.  Yield once to check
        # whether main had already finished the match or is still matching.
        Thread.pass
        still_in_match = main.backtrace&.any? { it.include?("match?") }
      end
      assert_equal(false, result)
      begin
        th.join
      rescue RuntimeError => e
        assert_match(/temporarily locked/, e.message)
        assert_operator(s.size, :>, 1)
        return
      end
      flunk "RuntimeError expected but nothing was raised." if still_in_match
      if Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0 > 10
        omit "the match finished before str.replace"
      end
      n *= 2
    end
  end

  def test_match_unlocks_string_on_exception
    s, result, th = match_with_thread_in_match { |_, main| main.raise(Interrupt) }
    th.join
    assert_kind_of(Interrupt, result)
    assert_nothing_raised { s << "x" }
  end

  def test_match_concurrently_on_same_string
    re = /(\w)\1*\d/
    # the main thread takes the lock, the other matches without it
    s, _, th = match_with_thread_in_match(re) { |str| re.match?(str) }
    in_match = -> { th.backtrace&.any? { it.include?("match?") } }
    Thread.pass until in_match.() || !th.alive?
    omit "the other match finished first" unless th.alive?
    begin
      s.replace("x") # nobody holds the lock now
    rescue RuntimeError => e
      raise unless e.message.include?("temporarily locked")
      omit "the other match started after the lock was released"
    end
    # the replace happened in the other match only if it is still running
    omit "the other match finished first" unless in_match.()
    assert_raise_with_message(RuntimeError, /string modified/) { th.join }
  end

  def test_eqq
    assert_equal(false, /../ === nil)
  end

  def test_eql
    require '-test-/regexp'
  rescue LoadError
  else
    assert_equal(/^[0-9]/, Bug::Regexp.new_binary("^[0-9]"))
  end

  def test_match_encodings
    re = Regexp.new('(?<letter>.)a', Regexp::IGNORECASE)
    strings = [Encoding::UTF_8, Encoding::EUC_JP, Encoding::Windows_31J].map do |enc|
      "\u3042A".encode(enc)
    end
    strings.each do |str|
      assert_equal str[0], re.match(str)[:letter]
    end

    GC.start
    strings.reverse_each do |str|
      assert_equal str[0], re.match(str)[:letter]
    end
    assert_equal Encoding::US_ASCII, re.encoding
    assert_equal "b", re.match("bA")[:letter]
  end

  def test_match_encodings_with_coderange_known_or_not
    require 'objspace'
    coderange = ->(str) { ObjectSpace.dump(str)[/"coderange":"(\w+)"/, 1] }
    unscanned = ->(bytes, enc) {
      [bytes].pack("a*").force_encoding(enc).tap {|str| assert_equal("unknown", coderange[str]) }
    }
    scanned = ->(bytes, enc) {
      unscanned[bytes, enc].tap(&:valid_encoding?).tap {|str| assert_not_equal("unknown", coderange[str]) }
    }

    strings = [
      ["ab", Encoding::UTF_8], ["\xE3\x81\x82b", Encoding::UTF_8], ["\xFFb", Encoding::UTF_8],
      ["ab", Encoding::US_ASCII], ["\xE3b", Encoding::US_ASCII],
      ["ab", Encoding::BINARY], ["\xE3\x81\x82b", Encoding::BINARY],
      ["ab", Encoding::EUC_JP], ["\xA4\xA2b", Encoding::EUC_JP], ["\xFFb", Encoding::EUC_JP],
    ]
    utf8 = "\xE3\x81\x82"
    eucjp = "\xA4\xA2"
    invalid = ArgumentError
    incompatible = Encoding::CompatibilityError
    warning = %r{historical binary regexp match /\.\.\./n against}
    in_string_encoding = ["a", utf8, invalid, "a", invalid, "a", "\xE3", "a", eucjp, invalid]
    regexps = [
      [Regexp.new(".".encode(Encoding::US_ASCII)), false, in_string_encoding],
      [Regexp.new(".".encode(Encoding::UTF_8)), false, in_string_encoding],
      [Regexp.new(".".encode(Encoding::EUC_JP)), false, in_string_encoding],
      [Regexp.new(".", Regexp::NOENCODING), false,
       ["a", [utf8, warning], invalid, "a", invalid, "a", "\xE3", "a", [eucjp, warning], invalid]],
      [Regexp.new(".".encode(Encoding::UTF_8), Regexp::FIXEDENCODING), true,
       ["a", utf8, invalid, "a", invalid, "a", incompatible, "a", incompatible, invalid]],
      [Regexp.new(".".encode(Encoding::EUC_JP), Regexp::FIXEDENCODING), true,
       ["a", incompatible, invalid, "a", invalid, "a", incompatible, "a", eucjp, invalid]],
      [Regexp.new("\\xFF|.", Regexp::NOENCODING), true,
       ["a", incompatible, invalid, "a", invalid, "a", "\xE3", "a", incompatible, invalid]],
    ]

    regexps.each do |re, fixed, results|
      assert_equal(fixed, re.fixed_encoding?, re.inspect)
      strings.zip(results) do |(bytes, enc), (expected, expected_warning)|
        [unscanned, scanned].each do |string|
          message = "#{re.inspect} =~ #{bytes.dump} in #{enc}"
          if expected.is_a?(Class)
            assert_raise(expected, message) { re.match?(string[bytes, enc]) }
            assert_raise(expected, message) { re =~ string[bytes, enc] }
          else
            assert_warning(expected_warning || "", message) do
              assert_equal(true, re.match?(string[bytes, enc]), message)
            end
            assert_warning(expected_warning || "", message) do
              assert_equal(0, re =~ string[bytes, enc], message)
            end
            assert_equal(expected.b, $~[0].b, message)
          end
        end
      end
    end

    assert_raise(TypeError) { Regexp.allocate.match?(scanned["ab", Encoding::UTF_8]) }
    assert_raise(TypeError) { Regexp.allocate =~ scanned["\xE3\x81\x82b", Encoding::UTF_8] }
  end

  def test_quote
    assert_equal("\xff", Regexp.quote([0xff].pack("C")))
    assert_equal("\\ ", Regexp.quote("\ "))
    assert_equal("\\t", Regexp.quote("\t"))
    assert_equal("\\n", Regexp.quote("\n"))
    assert_equal("\\r", Regexp.quote("\r"))
    assert_equal("\\f", Regexp.quote("\f"))
    assert_equal("\\v", Regexp.quote("\v"))
    assert_equal("\u3042\\t", Regexp.quote("\u3042\t"))
    assert_equal("\\t\xff", Regexp.quote("\t" + [0xff].pack("C")))

    bug13034 = '[ruby-core:78646] [Bug #13034]'
    str = "\x00".force_encoding("UTF-16BE")
    assert_equal(str, Regexp.quote(str), bug13034)
  end

  def test_try_convert
    assert_equal(/re/, Regexp.try_convert(/re/))
    assert_nil(Regexp.try_convert("re"))

    o = Object.new
    assert_nil(Regexp.try_convert(o))
    def o.to_regexp() /foo/ end
    assert_equal(/foo/, Regexp.try_convert(o))
  end

  def test_union2
    assert_equal(/(?!)/, Regexp.union)
    assert_equal(/foo/, Regexp.union(/foo/))
    assert_equal(/foo/, Regexp.union([/foo/]))
    assert_equal(/\t/, Regexp.union("\t"))
    assert_equal(/(?-mix:\u3042)|(?-mix:\u3042)/, Regexp.union(/\u3042/, /\u3042/))
    assert_equal("\u3041", "\u3041"[Regexp.union(/\u3042/, "\u3041")])
  end

  def test_dup
    assert_equal(//, //.dup)
    assert_raise(FrozenError) { //.dup.instance_eval { initialize_copy(/a/) } }
  end

  def test_copies_outlive_original
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    begin;
      copies = 100.times.map {|i| Regexp.new(Regexp.new("(?<n>a+)#{i}")).dup }
      GC.start
      copies.each_with_index do |re, i|
        assert_equal("aa", re.match("xaa#{i}")[:n])
        assert_equal("aa".encode("EUC-JP"), re.match([0x3042].pack("U").encode("EUC-JP") + "aa#{i}")[:n])
      end
      copies = nil
      GC.start
    end;
  end

  def test_literals_share_program
    omit "Onigmo compiles each literal" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_separately(%w[-robjspace], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      slot_size = ObjectSpace.memsize_of(Regexp.allocate)
      src = "/(?<word>sh[a-z]+)red/"
      a, b = Array.new(2) { eval(src) }
      assert_not_same(a, b)
      assert_operator(ObjectSpace.memsize_of(a), :>, slot_size)
      assert_equal(slot_size, ObjectSpace.memsize_of(b))
      assert_equal(%w[shared sha], a.match("a shared program").to_a)
      assert_equal(%w[shared sha], b.match("a shared program").to_a)
      assert_equal("sha".encode("EUC-JP"), b.match(([0x3042].pack("U") + "shared").encode("EUC-JP"))[:word])
      assert_equal(%w[shared sha], b.dup.match("a shared program").to_a)

      bin = RubyVM::InstructionSequence.compile(src).to_binary
      c, d = Array.new(2) { RubyVM::InstructionSequence.load_from_binary(bin).eval }
      assert_equal(slot_size, ObjectSpace.memsize_of(d))
      assert_equal(c.match("a shared program").to_a, d.match("a shared program").to_a)

      others = [
        "#{src}i", "#{src}n", "#{src}u", "# encoding: euc-jp\n#{src}",
        "# regexp_feature_set: 4.1\n#{src}",
      ].map { |s| eval(s) }
      others.each do |re|
        assert_operator(ObjectSpace.memsize_of(re), :>, slot_size, re.inspect)
        assert_equal("sha", re.match("a shared program")[:word])
      end
    end;
  end

  def test_literal_outlives_the_first_of_its_regexps
    omit "Onigmo compiles each literal" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_separately(%w[-robjspace], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      slot_size = ObjectSpace.memsize_of(Regexp.allocate)
      srcs = Array.new(100) { |i| "/(?<n>a+)#{i}/" }
      firsts = srcs.map { |s| eval(s) }
      seconds = srcs.map { |s| eval(s) }
      seconds.each { |re| assert_equal(slot_size, ObjectSpace.memsize_of(re)) }
      firsts.clear
      GC.start
      seconds.each_with_index do |re, i|
        assert_equal("aa", re.match("xaa#{i}")[:n])
        assert_equal("aa", eval(srcs[i]).match("xaa#{i}")[:n])
      end
      seconds = nil
      GC.start
      srcs.each_with_index { |s, i| assert_equal("aa", eval(s).match("xaa#{i}")[:n]) }
    end;
  end

  def test_literals_in_ractors_share_program
    omit "Onigmo compiles each literal" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60, require: "objspace")
    begin;
      Warning[:experimental] = false
      slot_size = ObjectSpace.memsize_of(Regexp.allocate)
      srcs = Ractor.make_shareable(Array.new(50) { |i| "/(?<n>r+)#{i}/" })
      firsts = srcs.map { |s| eval(s) }
      rs = Array.new(4) do
        Ractor.new(srcs) do |srcs|
          Array.new(20) { srcs.map { |s| eval(s) } }.flatten
        end
      end
      rs.each do |r|
        r.value.each do |re|
          i = Integer(re.source[/\d+/])
          assert_equal(slot_size, ObjectSpace.memsize_of(re))
          assert_equal("rr", re.match("xrr#{i}")[:n])
        end
      end
      firsts.each_with_index { |re, i| assert_equal("rr", re.match("xrr#{i}")[:n]) }
    end;
  end

  def test_constant_interpolation
    mod = Module.new
    mod.const_set(:A, "a+")
    make = mod.module_eval('-> { /x#{A}/ }')
    first = make.()
    second = make.()
    refute_same(first, second)
    assert_predicate(second, :frozen?)
    assert_equal("xa+", second.source)
    assert_equal("xaa", second.match("-xaa")[0])
    GC.start
    assert_equal("xaa", make.().match("-xaa")[0])
    mod.send(:remove_const, :A)
    mod.const_set(:A, "b+")
    assert_equal("xb+", make.().source)
    assert_equal("xbb", make.().match("-xaxbb")[0])
    assert_equal("xaa", first.match("-xaa")[0])
  end

  def test_constant_interpolation_warns_each_time
    mod = Module.new
    mod.const_set(:A, "a")
    make = mod.module_eval('-> { /#{A}[bb]/ }')
    2.times do
      assert_warning(/duplicated range/) { make.() }
    end
  end

  def test_constant_interpolation_in_ractors
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      Warning[:experimental] = false
      makes = Array.new(100) do |i|
        mod = Module.new
        mod.const_set(:A, "(?<n>r+)#{i}".freeze)
        Ractor.make_shareable(mod.module_eval('-> { /x#{A}/ }'))
      end
      rs = Array.new(4) do
        Ractor.new(makes) do |makes|
          Array.new(20) { makes.each_with_index.map { |make, i| make.().match("xrr#{i}")[:n] } }.flatten
        end
      end
      rs.each { |r| r.value.each { |n| assert_equal("rr", n) } }
    end;
  end

  def test_interpolation_in_encodings
    x = "b"
    re = /a#{x}c/
    assert_equal(1, re =~ "xabc")
    assert_equal(1, re =~ "xabc".b)
    assert_equal(1, re =~ "\u3042abc")
    re = /#{x}\u3042/
    assert_equal(Encoding::UTF_8, re.encoding)
    assert_equal(1, re =~ "ab\u3042")
    assert_raise(Encoding::CompatibilityError) { re =~ "\xa4\xa2".force_encoding("EUC-JP") }
    re = /#{x}\xff/n
    assert_equal(Encoding::BINARY, re.encoding)
    assert_equal(1, re =~ "ab\xff".b)
    re = /(?<n>#{x}+)\k<n>/
    assert_equal("bb", re.match("abbbb")[:n])
  end

  def test_regsub
    assert_equal("fooXXXbaz", "foobarbaz".sub!(/bar/, "XXX"))
    s = [0xff].pack("C")
    assert_equal(s, "X".sub!(/./, s))
    assert_equal('\\' + s, "X".sub!(/./, '\\' + s))
    assert_equal('\k', "foo".sub!(/.../, '\k'))
    assert_raise(RuntimeError) { "foo".sub!(/(?<x>o)/, '\k<x') }
    assert_equal('foo[bar]baz', "foobarbaz".sub!(/(b..)/, '[\0]'))
    assert_equal('foo[foo]baz', "foobarbaz".sub!(/(b..)/, '[\`]'))
    assert_equal('foo[baz]baz', "foobarbaz".sub!(/(b..)/, '[\\\']'))
    assert_equal('foo[r]baz', "foobarbaz".sub!(/(b)(.)(.)/, '[\+]'))
    assert_equal('foo[\\]baz', "foobarbaz".sub!(/(b..)/, '[\\\\]'))
    assert_equal('foo[\z]baz', "foobarbaz".sub!(/(b..)/, '[\z]'))
  end

  def test_regsub_K
    bug8856 = '[ruby-dev:47694] [Bug #8856]'
    result = "foobarbazquux/foobarbazquux".gsub(/foo\Kbar/, "")
    assert_equal('foobazquux/foobazquux', result, bug8856)
  end

  def test_alternation_compile_error_no_memory_leak
    # A compile error in the 2nd+ branch of a top-level alternation leaked the
    # partially parsed branch (parse_subexp freed the alternation list but not
    # the node parse_branch had built so far). Regexp#to_s reaches this path
    # for every /(?:a|b)c(d)/-shaped regexp.
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~"end;"}", "[Bug #22384]", rss: true, samples: 2..100)
      code = proc do
        Regexp.new("a|b(c") rescue nil
        /(?:a|b)c(d)/.to_s
      end

    begin;
      3_000.times(&code)
    end;
  end

  def test_regsub_no_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~"end;"}", rss: true, samples: 2..100)
      code = proc do
        "aaaaaaaaaaa".gsub(/a/, "")
      end

    begin;
      1_000.times(&code)
    end;
  end

  def test_regsub_no_memory_leak_many_captures
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~"end;"}", rss: true, samples: 2..100)
      code = proc do
        "aaaaaaaaaaa".gsub(/(a)(b)?(c)?(d)?(e)?(f)?(g)?(h)?/, "")
      end

    begin;
      1_000.times(&code)
    end;
  end

  def test_extended_comment_compiled_again_for_string
    e = Encoding::EMACS_MULE
    c = "\x8E\xDA".dup.force_encoding(e)
    re = Regexp.new("()()#\x8E\xDA()()".dup.force_encoding(e), Regexp::EXTENDED)
    assert_equal(3, re.match("ab").size)
    assert_equal(3, re.match(c).size)
    assert_send([c, :start_with?, re])
    assert_equal(3, $~.size)
    re = Regexp.new("a#\x8E\xDAb\nc".dup.force_encoding(e), Regexp::EXTENDED)
    assert_match(re, "ac")
    assert_match(re, c + "ac")
    assert_no_match(re, c + "ab")
  end

  def test_ignorecase
    v = assert_deprecated_warning(/variable \$= is no longer effective/) { $= }
    assert_equal(false, v)
    assert_deprecated_warning(/variable \$= is no longer effective; ignored/) { $= = nil }
  end

  def test_match_setter
    /foo/ =~ "foo"
    m = $~
    /bar/ =~ "bar"
    $~ = m
    assert_equal("foo", $&)
  end

  def test_match_setter_with_copy
    [:dup, :clone].each do |copy|
      [false, true].each do |freeze|
        m = /a/.match("a").public_send(copy)
        m.freeze if freeze
        $~ = m
        /b/ =~ "b"
        assert_equal("a", m[0], "#{copy}, freeze: #{freeze}")
        assert_equal("b", $&)
      end
    end
  end

  def test_match_without_regexp
    # create a MatchData for each assertion because the internal state may change
    test = proc {|&blk| "abc".sub("a", ""); blk.call($~) }

    bug10877 = '[ruby-core:68209] [Bug #10877]'
    bug18160 = '[Bug #18160]'
    test.call {|m| assert_raise_with_message(IndexError, /foo/, bug10877) {m["foo"]} }
    key = "\u{3042}"
    [Encoding::UTF_8, Encoding::Shift_JIS, Encoding::EUC_JP].each do |enc|
      idx = key.encode(enc)
      pat = /#{idx}/
      EnvUtil.with_default_internal(enc) do
        test.call {|m| assert_raise_with_message(IndexError, pat, bug10877) {m[idx]} }
        test.call {|m| assert_raise_with_message(IndexError, pat, bug18160) {m.offset(idx)} }
        test.call {|m| assert_raise_with_message(IndexError, pat, bug18160) {m.begin(idx)} }
        test.call {|m| assert_raise_with_message(IndexError, pat, bug18160) {m.end(idx)} }
      end
    end
    test.call {|m| assert_equal(/a/, m.regexp) }
    test.call {|m| assert_equal("abc", m.string) }
    test.call {|m| assert_equal(1, m.size) }
    test.call {|m| assert_equal(0, m.begin(0)) }
    test.call {|m| assert_equal(1, m.end(0)) }
    test.call {|m| assert_equal([0, 1], m.offset(0)) }
    test.call {|m| assert_equal([], m.captures) }
    test.call {|m| assert_equal([], m.names) }
    test.call {|m| assert_equal({}, m.named_captures) }
    test.call {|m| assert_equal(/a/.match("abc"), m) }
    test.call {|m| assert_equal(/a/.match("abc").hash, m.hash) }
    test.call {|m| assert_equal("bc", m.post_match) }
    test.call {|m| assert_equal("", m.pre_match) }
    test.call {|m| assert_equal(["a", nil], m.values_at(0, 1)) }
  end

  def test_last_match
    /(...)(...)(...)(...)?/.match("foobarbaz")
    assert_equal("foobarbaz", Regexp.last_match(0))
    assert_equal("foo", Regexp.last_match(1))
    assert_nil(Regexp.last_match(5))
    assert_nil(Regexp.last_match(-1))
  end

  def test_getter
    alias $__REGEXP_TEST_LASTMATCH__ $&
    alias $__REGEXP_TEST_PREMATCH__ $`
    alias $__REGEXP_TEST_POSTMATCH__ $'
    alias $__REGEXP_TEST_LASTPARENMATCH__ $+
    /(b)(.)(.)/.match("foobarbaz")
    assert_equal("bar", $__REGEXP_TEST_LASTMATCH__)
    assert_equal("foo", $__REGEXP_TEST_PREMATCH__)
    assert_equal("baz", $__REGEXP_TEST_POSTMATCH__)
    assert_equal("r", $__REGEXP_TEST_LASTPARENMATCH__)

    /(...)(...)(...)/.match("foobarbaz")
    assert_equal("baz", $+)
  end

  def test_index_with_assertion_before_leading_anychar_star
    assert_equal(4, "xxx\n\0".index(/^.*\0/m, 1))
    assert_equal(4, "aaaa \0".index(/\b.*\0/m, 1))
    assert_equal(4, "aaaa bx".index(/\b.*x/, 1))
    assert_equal(3, "aa\nb\0".index(/(?=b).*\0/m))
    assert_equal(2, "ab\n\0".index(/$.*\0/m))
    assert_equal(2, "aa\0".index(/(?!a).*\0/m))
    assert_equal(3, "xxx \0".index(/(?:^|\b).*\0/m, 1))
    assert_equal(2, "x\nyx".index(/^.*x/, 1))
  end

  def test_rindex_regexp
    # use eval because only one warning is shown for the same regexp literal
    pat = eval('/b../n')
    assert_equal(3, assert_warning(/binary regexp/) {"foobarbaz\u3042".rindex(pat, 5)})
  end

  def test_rindex_with_leading_anychar_star_multiline
    s = "0\n" + " " * 5
    assert_equal(0, s.rindex(/.*\S\R/m))
    assert_equal(0, s.rindex(/.*\S\R/m, 4))
    assert_equal(2, "ab0\n   ".rindex(/.*0\n/m))
    assert_equal(0, "abc".rindex(/.*/m, 0))
    assert_equal(3, "abc".rindex(/.*/m))
  end

  def assert_regexp(re, ss, fs = [], msg = nil)
    re = EnvUtil.suppress_warning {Regexp.new(re)} unless re.is_a?(Regexp)
    ss = [ss] unless ss.is_a?(Array)
    ss.each do |e, s|
      s ||= e
      assert_match(re, s, msg)
      m = re.match(s)
      assert_equal(e, m[0], msg)
    end
    fs = [fs] unless fs.is_a?(Array)
    fs.each {|s| assert_no_match(re, s, msg) }
  end
  alias check assert_regexp

  def assert_fail(re)
    assert_raise(RegexpError) { %r"#{ re }" }
  end
  alias failcheck assert_fail

  def test_parse
    check(/\*\+\?\{\}\|\(\)\<\>\`\'/, "*+?{}|()<>`'")
    check(/\A\w\W\z/, %w(a. b!), %w(.. ab))
    check(/\A.\b.\b.\B.\B.\z/, %w(a.aaa .a...), %w(aaaaa .....))
    check(/\A\s\S\z/, [' a', "\n."], ['  ', "\n\n", 'a '])
    check(/\A\d\D\z/, '0a', %w(00 aa))
    check(/\A\h\H\z/, %w(0g ag BH), %w(a0 af GG))
    check(/\Afoo\Z\s\z/, "foo\n", ["foo", "foo\nbar"])
    assert_equal(%w(a b c), "abc def".scan(/\G\w/))
    check(/\A\u3042\z/, "\u3042", ["", "\u3043", "a"])
    check(/\A(..)\1\z/, %w(abab ....), %w(abba aba))
    failcheck('\1')
    check(/\A\80\z/, "80", ["\100", ""])
    check(/\A\77\z/, "?")
    check(/\A\78\z/, "\7" + '8', ["\100", ""])
    check(assert_warning(/[Uu]nknown escape/) {eval('/\A\Qfoo\E\z/')}, "QfooE")
    check(/\Aa++\z/, "aaa")
    check('\Ax]\z', "x]")
    check(/x#foo/x, "x", "#foo")
    check(/\Ax#foo#{ "\n" }x\z/x, "xx", ["x", "x#foo\nx"])
    check(/\A\p{Alpha}\z/, ["a", "z"], [".", "", ".."])
    check(/\A\p{^Alpha}\z/, [".", "!"], ["!a", ""])
    check(/\A\n\z/, "\n")
    check(/\A\t\z/, "\t")
    check(/\A\r\z/, "\r")
    check(/\A\f\z/, "\f")
    check(/\A\a\z/, "\007")
    check(/\A\e\z/, "\033")
    check(/\A\v\z/, "\v")
    failcheck('(')
    failcheck('(?foo)')
    failcheck('/\p{foobarbazqux}/')
    failcheck('/\p{foobarbazqux' + 'a' * 1000 + '}/')
    failcheck('/[1-\w]/')
  end

  def test_exec
    check(/A*B/, %w(B AB AAB AAAB), %w(A))
    check(/\w*!/, %w(! a! ab! abc!), %w(abc))
    check(/\w*\W/, %w(! a" ab# abc$), %w(abc))
    check(/\w*\w/, %w(z az abz abcz), %w(!))
    check(/[a-z]*\w/, %w(z az abz abcz), %w(!))
    check(/[a-z]*\W/, %w(! a" ab# abc$), %w(A))
    check(/((a|bb|ccc|dddd)(1|22|333|4444))/i, %w(a1 bb1 a22), %w(a2 b1))
    check(/\u0080/, (1..4).map {|i| ["\u0080", "\u0080" * i] }, ["\u0081"])
    check(/\u0080\u0080/, (2..4).map {|i| ["\u0080" * 2, "\u0080" * i] }, ["\u0081"])
    check(/\u0080\u0080\u0080/, (3..4).map {|i| ["\u0080" * 3, "\u0080" * i] }, ["\u0081"])
    check(/\u0080\u0080\u0080\u0080/, (4..4).map {|i| ["\u0080" * 4, "\u0080" * i] }, ["\u0081"])
    check(/[^\u3042\u3043\u3044]/, %W(a b \u0080 \u3041 \u3045), %W(\u3042 \u3043 \u3044))
    check(/a.+/m, %W(a\u0080 a\u0080\u0080 a\u0080\u0080\u0080), %W(a))
    check(/a.+z/m, %W(a\u0080z a\u0080\u0080z a\u0080\u0080\u0080z), %W(az))
    check(/abc\B.\Bxyz/, %w(abcXxyz abc0xyz), %w(abc|xyz abc-xyz))
    check(/\Bxyz/, [%w(xyz abcXxyz), %w(xyz abc0xyz)], %w(abc xyz abc-xyz))
    check(/abc\B/, [%w(abc abcXxyz), %w(abc abc0xyz)], %w(abc xyz abc-xyz))
    failcheck('(?<foo>abc)\1')
    check(/^(A+|B+)(?>\g<1>)*[BC]$/, %w(AC BC ABC BAC AABBC), %w(AABB))
    check(/^(A+|B(?>\g<1>)*)[AC]$/, %w(AAAC BBBAAAAC), %w(BBBAAA))
    check(/^()(?>\g<1>)*$/, "", "a")
    check(/^(?>(?=a)(#{ "a" * 1000 }|))++$/, ["a" * 1000, "a" * 2000, "a" * 3000], ["", "a" * 500, "b" * 1000])
    check(assert_warning(/nested (?:repeat operator|quantifier)/) {eval('/^(?:a?)?$/')}, ["", "a"], ["aa"])
    check(assert_warning(/nested (?:repeat operator|quantifier)/) {eval('/^(?:a+)?$/')}, ["", "a", "aa"], ["ab"])
    check(/^(?:a?)+?$/, ["", "a", "aa"], ["ab"])
    check(/^a??[ab]/, [["a", "a"], ["a", "aa"], ["b", "b"], ["a", "ab"]], ["c"])
    check(/^(?:a*){3,5}$/, ["", "a", "aa", "aaa", "aaaa", "aaaaa", "aaaaaa"], ["b"])
    check(/^(?:a+){3,5}$/, ["aaa", "aaaa", "aaaaa", "aaaaaa"], ["", "a", "aa", "b"])
  end

  def test_parse_look_behind
    check(/(?<=A)B(?=C)/, [%w(B ABC)], %w(aBC ABc aBc))
    check(/(?<!A)B(?!C)/, [%w(B aBc)], %w(ABC aBC ABc))
    if Ruby::REGEXP_ENGINE == "naraku"
      check('(?<=.*)', [["", "a"]])
      check('(?<!.*)', [], ["", "a"])
    else
      failcheck('(?<=.*)')
      failcheck('(?<!.*)')
    end
    check(/(?<=A|B.)C/, [%w(C AC), %w(C BXC)], %w(C BC))
    check(/(?<!A|B.)C/, [%w(C C), %w(C BC)], %w(AC BXC))

    assert_not_match(/(?<!aa|b)c/i, "Aac")
    assert_not_match(/(?<!b|aa)c/i, "Aac")
  end

  def test_parse_kg
    check(/\A(.)(.)\k<1>(.)\z/, %w(abac abab ....), %w(abcd aaba xxx))
    check(/\A(.)(.)\k<-1>(.)\z/, %w(abbc abba ....), %w(abcd aaba xxx))
    if Ruby::REGEXP_ENGINE == "naraku"
      check(/\A(?<n>.)(?<x>\g<n>){0}(?<y>\k<n+0>){0}\g<x>\g<y>\z/, [], %w(aba abb))
    else
      check(/\A(?<n>.)(?<x>\g<n>){0}(?<y>\k<n+0>){0}\g<x>\g<y>\z/, "aba", "abb")
    end
    check(/\A(?<n>.)(?<x>\g<n>){0}(?<y>\k<n+1>){0}\g<x>\g<y>\z/, "abb", "aba")
    check(/\A(?<x>..)\k<x>\z/, %w(abab ....), %w(abac abba xxx))
    check(/\A(.)(..)\g<-1>\z/, "abcde", %w(.... ......))
    failcheck('\k<x>')
    failcheck('\k<')
    failcheck('\k<>')
    failcheck('\k<.>')
    failcheck('\k<x.>')
    failcheck('\k<1.>')
    failcheck('\k<x')
    failcheck('\k<x+')
    failcheck('()\k<-2>')
    failcheck('()\g<-2>')
    check(/\A(?<x>.)(?<x>.)\k<x>\z/, %w(aba abb), %w(abc .. ....))
    check(/\A(?<x>.)(?<x>.)\k<x>\z/i, %w(aba ABa abb ABb), %w(abc .. ....))
    check('\k\g', "kg")
    if Ruby::REGEXP_ENGINE == "naraku"
      check('(.\g<1>)', [], ["", "a", "aa"])
    else
      failcheck('(.\g<1>)')
    end
    failcheck('(.\g<2>)')
    failcheck('(?=\g<1>)')
    failcheck('((?=\g<1>))')
    failcheck('(\g<1>|.)')
    failcheck('(.|\g<1>)')
    check(/(!)(?<=(a)|\g<1>)/, ["!"], %w(a))
    check(/^(a|b\g<1>c)$/, %w(a bac bbacc bbbaccc), %w(bbac bacc))
    check(/^(a|b\g<2>c)(B\g<1>C){0}$/, %w(a bBaCc bBbBaCcCc bBbBbBaCcCcCc), %w(bBbBaCcC BbBaCcCc))
    if Ruby::REGEXP_ENGINE == "naraku"
      check(/\A(?<n>.|X\g<n>)(?<x>\g<n>){0}(?<y>\k<n+0>){0}\g<x>\g<y>\z/, "XXabXa", %w(XXaXbXXa abb))
    else
      check(/\A(?<n>.|X\g<n>)(?<x>\g<n>){0}(?<y>\k<n+0>){0}\g<x>\g<y>\z/, "XXaXbXXa", %w(XXabXa abb))
    end
    check(/\A(?<n>.|X\g<n>)(?<x>\g<n>){0}(?<y>\k<n+1>){0}\g<x>\g<y>\z/, "XaXXbXXb", %w(aXXbXb aba))
    failcheck('(?<x>)(?<x>)(\g<x>)')
    check(/^(?<x>foo)(bar)\k<x>/, %w(foobarfoo), %w(foobar barfoo))
    check(/^(?<a>f)(?<a>o)(?<a>o)(?<a>b)(?<a>a)(?<a>r)(?<a>b)(?<a>a)(?<a>z)\k<a>{9}$/, %w(foobarbazfoobarbaz foobarbazbazbarfoo foobarbazzabraboof), %w(foobar barfoo))
  end

  def test_parse_curly_brace
    check(/\A{/, ["{", ["{", "{x"]])
    check(/\A{ /, ["{ ", ["{ ", "{ x"]])
    check(/\A{,}\z/, "{,}")
    check(/\A{}\z/, "{}")
    check(/\Aa{0}+\z/, "", %w(a aa aab))
    check(/\Aa{1}+\z/, %w(a aa), ["", "aab"])
    check(/\Aa{1,2}b{1,2}\z/, %w(ab aab abb aabb), ["", "aaabb", "abbb"])
    check(/(?!x){0,1}/, [ ['', 'ab'], ['', ''] ])
    check(/c\z{0,1}/, [ ['c', 'abc'], ['c', 'cab']], ['abd'])
    check(/\A{0,1}a/, [ ['a', 'abc'], ['a', '____abc']], ['bcd'])
    failcheck('.{100001}')
    failcheck('.{0,100001}')
    failcheck('.{1,0}')
    failcheck('{0}')
  end

  def test_parse_comment
    check(/\A(?#foo\)bar)\z/, "", "a")
    failcheck('(?#')
  end

  def test_invalid_raw_byte_escape_in_utf16
    {"UTF-16LE" => ['\x00\xD8', '\x00\xD8\x00\xDC'],
     "UTF-16BE" => ['\xD8\x00', '\xD8\x00\xDC\x00']}.each do |enc, (lone, pair)|
      assert_raise(RegexpError) { Regexp.new(lone.encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("(?i)#{lone}".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("[#{lone}]".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("[#{lone}a]".encode(enc)) }
      s = "\u{10000}".encode(enc)
      assert_match(Regexp.new(pair.encode(enc)), s)
      assert_match(Regexp.new("[#{pair}]".encode(enc)), s)
    end
  end

  def test_comment_separates_tokens
    assert_raise(RegexpError) { Regexp.new('\3(?#)43') }
    assert_raise(RegexpError) { Regexp.new("\\3#c\n43", Regexp::EXTENDED) }
    assert_raise(RegexpError) { Regexp.new("(?x:\\3#c\n43)") }
    re = Regexp.new('(a)(b)(c)\3(?#)43')
    assert_match(re, "abcc43")
    assert_not_match(re, "abc\u00e3")
    re = Regexp.new("(a)(b)(c)\\3#c\n43", Regexp::EXTENDED)
    assert_match(re, "abcc43")
    assert_not_match(re, "abc\u00e3")
    assert_match(/a(?#x)+b/, "aaab")
    assert_match(/a #x
                 +b/x, "aaab")

    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      assert_raise(RegexpError) {
        Regexp.new('(?~.*\3(?#)43.|(?i:\u{3380}))').match?("a\u3042")
      }
      assert_raise(RegexpError) {
        Regexp.new("(?~.*(?x:\\3#c\n43).|(?i:\\u{3380}))").match?("a\u3042")
      }
    end;
  end

  def test_emacs_mule_case_fold_at_mid_character
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      %w[Emacs-Mule stateless-ISO-2022-JP stateless-ISO-2022-JP-KDDI].each do |name|
        enc = Encoding.find(name)
        re = Regexp.new("(?i)(?!x)\x81\xa1{2}".b.force_encoding(enc))
        assert_nil(re.match("\x81\xa1\x9c\xf0\xa1\xa1".b.force_encoding(enc)))
        assert_equal(0, re =~ "\x81\xa1\x81\xa1".b.force_encoding(enc))
        assert_equal(1, re =~ "\x81\xa2\x81\xa1\x81\xa1".b.force_encoding(enc))
        re = Regexp.new("(?i)\x81\xa1".b.force_encoding(enc))
        assert_equal(1, re =~ "\x9c\xf0\xa1\xa1\x81\xa1".b.force_encoding(enc))
      end
    end;
  end

  def test_invalid_code_point_escape_in_utf16
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |enc|
      assert_raise(RegexpError) { Regexp.new("\\x{D801}".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("a\\x{D801}".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("a\\x{110000}".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("[\\x{D801}]".encode(enc)) }
      assert_raise(RegexpError) { Regexp.new("\\x{110000}".encode(enc)) }
      s = "\u{1F600}".encode(enc)
      assert_match(Regexp.new("\\x{1F600}".encode(enc)), s)
      assert_match(Regexp.new("[\\x{1F600}]".encode(enc)), s)
    end
  end

  def test_lookahead_literal_before_empty_class
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |enc|
      re = Regexp.new("(?=ab)[a&&b]{5}".encode(enc), Regexp::IGNORECASE)
      assert_no_match(re, "xab".encode(enc))
      re = Regexp.new("(?=abc)(?:[a&&b]{5}|a)".encode(enc), Regexp::IGNORECASE)
      assert_equal(2, re =~ "xxABC".encode(enc))
      assert_no_match(re, "xxABD".encode(enc))
    end
  end

  def test_keep_in_lookbehind
    if Ruby::REGEXP_ENGINE == "naraku"
      ['ab(?<=a\Kb)c', '(?<=a\Kb)', '(?<=\Ka)a'].each do |source|
        assert_raise(RegexpError) { Regexp.new(source) }
      end
      return
    end
    assert_equal([1, 3], Regexp.new('ab(?<=a\Kb)c').match("abc").byteoffset(0))
    assert_equal([2, 2], Regexp.new('(?<=a\Kb)').match("abc").byteoffset(0))
    assert_equal([2, 2], Regexp.new('(?<=a\Kb)').match("abc", 2).byteoffset(0))
    assert_equal([1, 2], Regexp.new('(?<=\Ka)a').match("aaaa").byteoffset(0))
    assert_equal([2, 3], Regexp.new('(?<=\Ka)a').match("aaaa", 2).byteoffset(0))
  end

  def test_char_type
    check(/\u3042\d/, ["\u30421", "\u30422"])

    # CClassTable cache test
    assert_match(/\u3042\d/, "\u30421")
    assert_match(/\u3042\d/, "\u30422")
  end

  def test_non_ascii_property_name_in_jis_encodings
    %w[Shift_JIS Windows-31J EUC-JP].each do |enc|
      ["\\p{\xC4ha}", "\\p{ab\xC4}", "\\P{\xC4ha}"].each do |src|
        assert_raise(RegexpError) { Regexp.new(src.b.force_encoding(enc)) }
      end
      assert_match(Regexp.new("\\p{Hiragana}".encode(enc)), "\u3042".encode(enc))
    end
  end

  def test_char_class
    failcheck('[]')
    failcheck('[x')
    check('\A[]]\z', "]", "")
    check('\A[]\.]+\z', %w(] . ]..]), ["", "["])
    check(/\A[\u3042]\z/, "\u3042", "\u3042aa")
    check(/\A[\u3042\x61]+\z/, ["aa\u3042aa", "\u3042\u3042", "a"], ["", "b"])
    check(/\A[\u3042\x61\x62]+\z/, "abab\u3042abab\u3042")
    check(/\A[abc]+\z/, "abcba", ["", "ada"])
    check(/\A[\w][\W]\z/, %w(a. b!), %w(.. ab))
    check(/\A[\s][\S]\z/, [' a', "\n."], ['  ', "\n\n", 'a '])
    check(/\A[\d][\D]\z/, '0a', %w(00 aa))
    check(/\A[\h][\H]\z/, %w(0g ag BH), %w(a0 af GG))
    check(/\A[\p{Alpha}]\z/, ["a", "z"], [".", "", ".."])
    check(/\A[\p{^Alpha}]\z/, [".", "!"], ["!a", ""])
    check(/\A[\xff]\z/, "\xff", ["", "\xfe"])
    check(/\A[\80]+\z/, "8008", ["\\80", "\100", "\1000"])
    check(/\A[\77]+\z/, "???")
    check(/\A[\78]+\z/, "\788\7")
    check(/\A[\0]\z/, "\0")
    check(/\A[[:0]]\z/, [":", "0"], ["", ":0"])
    check(/\A[0-]\z/, ["0", "-"], "0-")
    check('\A[a-&&\w]\z', "a", "-")
    check('\A[--0]\z', ["-", "/", "0"], ["", "1"])
    check('\A[\'--0]\z', %w(* + \( \) 0 ,), ["", ".", "1"])
    check(/\A[a-b-]\z/, %w(a b -), ["", "c"])
    check('\A[a-b-&&\w]\z', %w(a b), ["", "-"])
    check('\A[a-b-&&\W]\z', "-", ["", "a", "b"])
    check('\A[a-c-e]\z', %w(a b c e -), %w(d))
    check(/\A[a-f&&[^b-c]&&[^e]]\z/, %w(a d f), %w(b c e g 0))
    check(/\A[[^b-c]&&[^e]&&a-f]\z/, %w(a d f), %w(b c e g 0))
    check(/\A[\n\r\t]\z/, ["\n", "\r", "\t"])
    failcheck('[9-1]')

    assert_match(/\A\d+\z/, "0123456789")
    assert_no_match(/\d/, "\uff10\uff11\uff12\uff13\uff14\uff15\uff16\uff17\uff18\uff19")
    assert_match(/\A\w+\z/, "09azAZ_")
    assert_no_match(/\w/, "\uff10\uff19\uff41\uff5a\uff21\uff3a")
    assert_match(/\A\s+\z/, "\r\n\v\f\r\s")
    assert_no_match(/\s/, "\u0085")
  end

  def test_posix_bracket
    check(/\A[[:alpha:]0]\z/, %w(0 a), %w(1 .))
    check(assert_warning(/duplicated range/) {eval('/\A[[:^alpha:]0]\z/')}, %w(0 1 .), "a")
    check(assert_warning(/duplicated range/) {eval('/\A[[:alpha\:]]\z/')}, %w(a l p h a :), %w(b 0 1 .))
    check(assert_warning(/duplicated range/) {eval('/\A[[:alpha:foo]0]\z/')}, %w(0 a), %w(1 .))
    check(/\A[[:xdigit:]&&[:alpha:]]\z/, "a", %w(g 0))
    if Ruby::REGEXP_ENGINE == "naraku"
      failcheck('\A[[:abcdefghijklmnopqrstu:]]+\z')
    else
      check('\A[[:abcdefghijklmnopqrstu:]]+\z', "[]")
    end
    failcheck('[[:alpha')
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_warning('') {failcheck('[[:alpha:')}
    else
      assert_warning(/duplicated range/) {failcheck('[[:alpha:')}
    end
    failcheck('[[:alp:]]')

    assert_match(/\A[[:digit:]]+\z/, "\uff10\uff11\uff12\uff13\uff14\uff15\uff16\uff17\uff18\uff19")
    assert_match(/\A[[:alnum:]]+\z/, "\uff10\uff19\uff41\uff5a\uff21\uff3a")
    assert_match(/\A[[:space:]]+\z/, "\r\n\v\f\r\s\u0085")
    assert_match(/\A[[:ascii:]]+\z/, "\x00\x7F")
    assert_no_match(/[[:ascii:]]/, "\x80\xFF")

    assert_match(/[[:word:]]/, "\u{200C}")
    assert_match(/[[:word:]]/, "\u{200D}")
  end

  def test_too_many_multibyte_ranges_in_intersection
    omit "The limit on the multibyte ranges in an intersection is Onigmo's" if Ruby::REGEXP_ENGINE == "naraku"
    chars = (0...9999).map {|i| (0x4e00 + 2 * i).chr("UTF-8") }.join
    cc = "[[:^ascii:][^#{chars}]&&[^\u9fff]&&x]"
    assert_raise(RegexpError) { Regexp.new(cc, Regexp::IGNORECASE) }
    assert_raise(RegexpError) { Regexp.new("[x&&#{cc}]", Regexp::IGNORECASE) }
    assert_raise(RegexpError) { Regexp.new(cc.encode("UTF-16LE"), Regexp::IGNORECASE) }
  end

  def test_char_class_intersection_error_no_memory_leak
    assert_no_memory_leak([], "#{<<~'begin;'}", "#{<<~'end;'}", rss: true, samples: 2..100)
      chars = (0...3000).map {|i| (0x4e00 + 2 * i).chr("UTF-8") }.join
      pat = "[x&&[^#{chars}]\\p{Foo}]"
      code = proc do
        Regexp.new(pat) rescue nil
      end

    begin;
      20.times(&code)
    end;
  end

  def test_cclass_R
    assert_match(/\A\R\z/, "\r")
    assert_match(/\A\R\z/, "\n")
    assert_match(/\A\R\z/, "\f")
    assert_match(/\A\R\z/, "\v")
    assert_match(/\A\R\z/, "\r\n")
    assert_match(/\A\R\z/, "\u0085")
    assert_match(/\A\R\z/, "\u2028")
    assert_match(/\A\R\z/, "\u2029")
  end

  def test_cclass_X
    assert_match(/\A\X\z/, "\u{20 200d}")
    assert_match(/\A\X\z/, "\u{600 600}")
    assert_match(/\A\X\z/, "\u{600 20}")
    assert_match(/\A\X\z/, "\u{261d 1F3FB}")
    assert_match(/\A\X\z/, "\u{1f600}")
    assert_match(/\A\X\z/, "\u{20 324}")
    assert_match(/\A\X\X\z/, "\u{a 324}")
    assert_match(/\A\X\X\z/, "\u{d 324}")
    assert_match(/\A\X\z/, "\u{1F477 1F3FF 200D 2640 FE0F}")
    assert_match(/\A\X\z/, "\u{1F468 200D 1F393}")
    assert_match(/\A\X\z/, "\u{1F46F 200D 2642 FE0F}")
    assert_match(/\A\X\z/, "\u{1f469 200d 2764 fe0f 200d 1f469}")

    assert_warning('') {/\X/ =~ "\u{a0}"}
  end

  def test_backward
    assert_equal(3, "foobar".rindex(/b.r/i))
    assert_equal(nil, "foovar".rindex(/b.r/i))
    assert_equal(3, ("foo" + "bar" * 1000).rindex(/#{"bar"*1000}/))
    assert_equal(4, ("foo\nbar\nbaz\n").rindex(/bar/i))
  end

  def test_uninitialized
    assert_raise(TypeError) { Regexp.allocate.hash }
    assert_raise(TypeError) { Regexp.allocate.eql? Regexp.allocate }
    assert_raise(TypeError) { Regexp.allocate == Regexp.allocate }
    assert_raise(TypeError) { Regexp.allocate =~ "" }
    assert_equal(false, Regexp.allocate === Regexp.allocate)
    assert_nil(~Regexp.allocate)
    assert_raise(TypeError) { Regexp.allocate.match("") }
    assert_raise(TypeError) { Regexp.allocate.to_s }
    assert_match(/^#<Regexp:.*>$/, Regexp.allocate.inspect)
    assert_raise(TypeError) { Regexp.allocate.source }
    assert_raise(TypeError) { Regexp.allocate.casefold? }
    assert_raise(TypeError) { Regexp.allocate.options }
    assert_equal(Encoding.find("ASCII-8BIT"), Regexp.allocate.encoding)
    assert_equal(false, Regexp.allocate.fixed_encoding?)
    assert_raise(TypeError) { Regexp.allocate.names }
    assert_raise(TypeError) { Regexp.allocate.named_captures }

    assert_not_respond_to(MatchData, :allocate)
=begin
    assert_raise(TypeError) { MatchData.allocate.hash }
    assert_raise(TypeError) { MatchData.allocate.regexp }
    assert_raise(TypeError) { MatchData.allocate.names }
    assert_raise(TypeError) { MatchData.allocate.size }
    assert_raise(TypeError) { MatchData.allocate.length }
    assert_raise(TypeError) { MatchData.allocate.offset(0) }
    assert_raise(TypeError) { MatchData.allocate.begin(0) }
    assert_raise(TypeError) { MatchData.allocate.end(0) }
    assert_raise(TypeError) { MatchData.allocate.to_a }
    assert_raise(TypeError) { MatchData.allocate[:foo] }
    assert_raise(TypeError) { MatchData.allocate.captures }
    assert_raise(TypeError) { MatchData.allocate.values_at }
    assert_raise(TypeError) { MatchData.allocate.pre_match }
    assert_raise(TypeError) { MatchData.allocate.post_match }
    assert_raise(TypeError) { MatchData.allocate.to_s }
    assert_match(/^#<MatchData:.*>$/, MatchData.allocate.inspect)
    assert_raise(TypeError) { MatchData.allocate.string }
    $~ = MatchData.allocate
    assert_raise(TypeError) { $& }
    assert_raise(TypeError) { $` }
    assert_raise(TypeError) { $' }
    assert_raise(TypeError) { $+ }
=end
  end

  def test_unicode
    assert_match(/^\u3042{0}\p{Any}$/, "a")
    assert_match(/^\u3042{0}\p{Any}$/, "\u3041")
    assert_match(/^\u3042{0}\p{Any}$/, "\0")
    assert_match(/^\p{Lo}{4}$/u, "\u3401\u4E01\u{20001}\u{2A701}")
    assert_no_match(/^\u3042{0}\p{Any}$/, "\0\0")
    assert_no_match(/^\u3042{0}\p{Any}$/, "")
    assert_raise(SyntaxError) { eval('/^\u3042{0}\p{' + "\u3042" + '}$/') }
    assert_raise(SyntaxError) { eval('/^\u3042{0}\p{' + 'a' * 1000 + '}$/') }
    assert_raise(SyntaxError) { eval('/^\u3042{0}\p{foobarbazqux}$/') }
    assert_match(/^(\uff21)(a)\1\2$/i, "\uff21A\uff41a")
    assert_no_match(/^(\uff21)\1$/i, "\uff21A")
    assert_no_match(/^(\uff41)\1$/i, "\uff41a")
    assert_match(/^\u00df$/i, "\u00df")
    assert_match(/^\u00df$/i, "ss")
    #assert_match(/^(\u00df)\1$/i, "\u00dfss") # this must be bug...
    assert_match(/^\u00df{2}$/i, "\u00dfss")
    assert_no_match(/s/i, "\u00df")
    assert_no_match(/is/i, "i\u00df")
    assert_no_match(/f/i, "\ufb03")
    assert_match(/ss/i, "\u00df")
    assert_match(/^\u00c5$/i, "\u00c5")
    assert_match(/^\u00c5$/i, "\u00e5")
    assert_match(/^\u00c5$/i, "\u212b")
    assert_match(/^(\u00c5)\1\1$/i, "\u00c5\u00e5\u212b")
    assert_match(/^\u0149$/i, "\u0149")
    assert_match(/^\u0149$/i, "\u02bcn")
    #assert_match(/^(\u0149)\1$/i, "\u0149\u02bcn") # this must be bug...
    assert_match(/^\u0149{2}$/i, "\u0149\u02bcn")
    assert_match(/^\u0390$/i, "\u0390")
    assert_match(/^\u0390$/i, "\u03b9\u0308\u0301")
    #assert_match(/^(\u0390)\1$/i, "\u0390\u03b9\u0308\u0301") # this must be bug...
    assert_match(/^\u0390{2}$/i, "\u0390\u03b9\u0308\u0301")
    assert_match(/^\ufb05$/i, "\ufb05")
    assert_match(/^\ufb05$/i, "\ufb06")
    assert_match(/^\ufb05$/i, "st")
    #assert_match(/^(\ufb05)\1\1$/i, "\ufb05\ufb06st") # this must be bug...
    assert_match(/^\ufb05{3}$/i, "\ufb05\ufb06st")
    assert_match(/^\u03b9\u0308\u0301$/i, "\u0390")
  end

  def test_ignorecase_fold_longer_than_operand
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |enc|
      tail = "\u0103\u3042\u3044"
      s = ("x" * 16 + "\u1E98" + "y" * 8).encode(enc)
      re = Regexp.new(("x" * 16 + "(?i:w)" + tail).encode(enc))
      assert_match(re, ("x" * 16 + "W" + tail).encode(enc))
      assert_no_match(re, s)
      re = Regexp.new(("(?i:" + "x" * 16 + "w)" + tail).encode(enc))
      assert_match(re, ("x" * 16 + "W" + tail).encode(enc))
      assert_no_match(re, s)
      re = Regexp.new("(?-i:xyz)t(?-i:\u0103)".encode(enc), Regexp::IGNORECASE)
      assert_match(re, "xyzT\u0103".encode(enc))
      assert_no_match(re, "xyz\u1E97".encode(enc))
    end

    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      enc = Encoding::UTF_16LE
      re = Regexp.new("(?i:w)\u6203AB".encode(enc))
      assert_match(re, "W\u6203AB".encode(enc))
      assert_no_match(re, "\u1E98\u6203AB".encode(enc))
      re = Regexp.new("(?i:xw)\u6203AB".encode(enc))
      assert_match(re, "xW\u6203AB".encode(enc))
      assert_no_match(re, "x\u1E98\u6203AB".encode(enc))
    end;
  end

  def test_ignorecase_literal_search_at_end_of_string
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}", timeout: 30)
    begin;
      s = "x" * 100 + "\u212a\u00e9"
      s.chop!
      assert_no_match(/k\0A/i, s)
      assert_nil(s.rindex(/k\0A/i))
    end;
  end

  def test_unicode_age
    assert_unicode_age("\u261c", matches: %w"6.0 1.1", unmatches: [])

    assert_unicode_age("\u31f6", matches: %w"6.0 3.2", unmatches: %w"3.1 3.0 1.1")
    assert_unicode_age("\u2754", matches: %w"6.0", unmatches: %w"5.0 4.0 3.0 2.0 1.1")

    assert_unicode_age("\u32FF", matches: %w"12.1", unmatches: %w"12.0")
  end

  def test_unicode_age_14_0
    @matches = %w"14.0"
    @unmatches = %w"13.0"

    assert_unicode_age("\u{10570}")
    assert_unicode_age("\u9FFF")
    assert_unicode_age("\u{2A6DF}")
    assert_unicode_age("\u{2B738}")
  end

  def test_unicode_age_15_0
    @matches = %w"15.0"
    @unmatches = %w"14.0"

    assert_unicode_age("\u{0CF3}",
                       "KANNADA SIGN COMBINING ANUSVARA ABOVE RIGHT")
    assert_unicode_age("\u{0ECE}", "LAO YAMAKKAN")
    assert_unicode_age("\u{10EFD}".."\u{10EFF}",
                       "ARABIC SMALL LOW WORD SAKTA..ARABIC SMALL LOW WORD MADDA")
    assert_unicode_age("\u{1123F}".."\u{11241}",
                       "KHOJKI LETTER QA..KHOJKI VOWEL SIGN VOCALIC R")
    assert_unicode_age("\u{11B00}".."\u{11B09}",
                       "DEVANAGARI HEAD MARK..DEVANAGARI SIGN MINDU")
    assert_unicode_age("\u{11F00}".."\u{11F10}",
                       "KAWI SIGN CANDRABINDU..KAWI LETTER O")
    assert_unicode_age("\u{11F12}".."\u{11F3A}",
                       "KAWI LETTER KA..KAWI VOWEL SIGN VOCALIC R")
    assert_unicode_age("\u{11F3E}".."\u{11F59}",
                       "KAWI VOWEL SIGN E..KAWI DIGIT NINE")
    assert_unicode_age("\u{1342F}",
                       "EGYPTIAN HIEROGLYPH V011D")
    assert_unicode_age("\u{13439}".."\u{1343F}",
                       "EGYPTIAN HIEROGLYPH INSERT AT MIDDLE..EGYPTIAN HIEROGLYPH END WALLED ENCLOSURE")
    assert_unicode_age("\u{13440}".."\u{13455}",
                       "EGYPTIAN HIEROGLYPH MIRROR HORIZONTALLY..EGYPTIAN HIEROGLYPH MODIFIER DAMAGED")
    assert_unicode_age("\u{1B132}", "HIRAGANA LETTER SMALL KO")
    assert_unicode_age("\u{1B155}", "KATAKANA LETTER SMALL KO")
    assert_unicode_age("\u{1D2C0}".."\u{1D2D3}",
                       "KAKTOVIK NUMERAL ZERO..KAKTOVIK NUMERAL NINETEEN")
    assert_unicode_age("\u{1DF25}".."\u{1DF2A}",
                       "LATIN SMALL LETTER D WITH MID-HEIGHT LEFT HOOK..LATIN SMALL LETTER T WITH MID-HEIGHT LEFT HOOK")
    assert_unicode_age("\u{1E030}".."\u{1E06D}",
                       "MODIFIER LETTER CYRILLIC SMALL A..MODIFIER LETTER CYRILLIC SMALL STRAIGHT U WITH STROKE")
    assert_unicode_age("\u{1E08F}",
                       "COMBINING CYRILLIC SMALL LETTER BYELORUSSIAN-UKRAINIAN I")
    assert_unicode_age("\u{1E4D0}".."\u{1E4F9}",
                       "NAG MUNDARI LETTER O..NAG MUNDARI DIGIT NINE")
    assert_unicode_age("\u{1F6DC}", "WIRELESS")
    assert_unicode_age("\u{1F774}".."\u{1F776}",
                       "LOT OF FORTUNE..LUNAR ECLIPSE")
    assert_unicode_age("\u{1F77B}".."\u{1F77F}",
                       "HAUMEA..ORCUS")
    assert_unicode_age("\u{1F7D9}", "NINE POINTED WHITE STAR")
    assert_unicode_age("\u{1FA75}".."\u{1FA77}",
                       "LIGHT BLUE HEART..PINK HEART")
    assert_unicode_age("\u{1FA87}".."\u{1FA88}",
                       "MARACAS..FLUTE")
    assert_unicode_age("\u{1FAAD}".."\u{1FAAF}",
                       "FOLDING HAND FAN..KHANDA")
    assert_unicode_age("\u{1FABB}".."\u{1FABD}",
                       "HYACINTH..WING")
    assert_unicode_age("\u{1FABF}", "GOOSE")
    assert_unicode_age("\u{1FACE}".."\u{1FACF}",
                       "MOOSE..DONKEY")
    assert_unicode_age("\u{1FADA}".."\u{1FADB}",
                       "GINGER ROOT..PEA POD")
    assert_unicode_age("\u{1FAE8}", "SHAKING FACE")
    assert_unicode_age("\u{1FAF7}".."\u{1FAF8}",
                       "LEFTWARDS PUSHING HAND..RIGHTWARDS PUSHING HAND")
    assert_unicode_age("\u{2B739}",
                       "CJK UNIFIED IDEOGRAPH-2B739")
    assert_unicode_age("\u{31350}".."\u{323AF}",
                       "CJK UNIFIED IDEOGRAPH-31350..CJK UNIFIED IDEOGRAPH-323AF")
  end

  def test_unicode_age_15_1
    @matches   = %w"15.1"
    @unmatches = %w"15.0"

    # https://www.unicode.org/Public/15.1.0/ucd/DerivedAge.txt
    assert_unicode_age("\u{2FFC}".."\u{2FFF}",
                       "IDEOGRAPHIC DESCRIPTION CHARACTER SURROUND FROM RIGHT..IDEOGRAPHIC DESCRIPTION CHARACTER ROTATION")
    assert_unicode_age("\u{31EF}",
                       "IDEOGRAPHIC DESCRIPTION CHARACTER SUBTRACTION")
    assert_unicode_age("\u{2EBF0}".."\u{2EE5D}",
                       "CJK UNIFIED IDEOGRAPH-2EBF0..CJK UNIFIED IDEOGRAPH-2EE5D")
  end

  def test_unicode_age_16_0
    @matches   = %w"16.0"
    @unmatches = %w"15.1"

    # https://www.unicode.org/Public/16.0.0/ucd/DerivedAge.txt
    assert_unicode_age("\u{0897}",
                       "ARABIC PEPET")
    assert_unicode_age("\u{1B4E}".."\u{1B4F}",
                       "BALINESE INVERTED CARIK SIKI..BALINESE INVERTED CARIK PAREREN")
    assert_unicode_age("\u{1B7F}",
                       "BALINESE PANTI BAWAK")
    assert_unicode_age("\u{1C89}".."\u{1C8A}",
                       "CYRILLIC CAPITAL LETTER TJE..CYRILLIC SMALL LETTER TJE")
    assert_unicode_age("\u{2427}".."\u{2429}",
                       "SYMBOL FOR DELETE SQUARE CHECKER BOARD FORM..SYMBOL FOR DELETE MEDIUM SHADE FORM")
    assert_unicode_age("\u{31E4}".."\u{31E5}",
                       "CJK STROKE HXG..CJK STROKE SZP")
    assert_unicode_age("\u{A7CB}".."\u{A7CD}",
                       "LATIN CAPITAL LETTER RAMS HORN..LATIN SMALL LETTER S WITH DIAGONAL STROKE")
    assert_unicode_age("\u{A7DA}".."\u{A7DC}",
                       "LATIN CAPITAL LETTER LAMBDA..LATIN CAPITAL LETTER LAMBDA WITH STROKE")
    assert_unicode_age("\u{105C0}".."\u{105F3}",
                       "TODHRI LETTER A..TODHRI LETTER OO")
    assert_unicode_age("\u{10D40}".."\u{10D65}",
                       "GARAY DIGIT ZERO..GARAY CAPITAL LETTER OLD NA")
    assert_unicode_age("\u{10D69}".."\u{10D85}",
                       "GARAY VOWEL SIGN E..GARAY SMALL LETTER OLD NA")
    assert_unicode_age("\u{10D8E}".."\u{10D8F}",
                       "GARAY PLUS SIGN..GARAY MINUS SIGN")
    assert_unicode_age("\u{10EC2}".."\u{10EC4}",
                       "ARABIC LETTER DAL WITH TWO DOTS VERTICALLY BELOW..ARABIC LETTER KAF WITH TWO DOTS VERTICALLY BELOW")
    assert_unicode_age("\u{10EFC}",
                       "ARABIC COMBINING ALEF OVERLAY")
    assert_unicode_age("\u{11380}".."\u{11389}",
                       "TULU-TIGALARI LETTER A..TULU-TIGALARI LETTER VOCALIC LL")
    assert_unicode_age("\u{1138B}",
                       "TULU-TIGALARI LETTER EE")
    assert_unicode_age("\u{1138E}",
                       "TULU-TIGALARI LETTER AI")
    assert_unicode_age("\u{11390}".."\u{113B5}",
                       "TULU-TIGALARI LETTER OO..TULU-TIGALARI LETTER LLLA")
    assert_unicode_age("\u{113B7}".."\u{113C0}",
                       "TULU-TIGALARI SIGN AVAGRAHA..TULU-TIGALARI VOWEL SIGN VOCALIC LL")
    assert_unicode_age("\u{113C2}",
                       "TULU-TIGALARI VOWEL SIGN EE")
    assert_unicode_age("\u{113C5}",
                       "TULU-TIGALARI VOWEL SIGN AI")
    assert_unicode_age("\u{113C7}".."\u{113CA}",
                       "TULU-TIGALARI VOWEL SIGN OO..TULU-TIGALARI SIGN CANDRA ANUNASIKA")
    assert_unicode_age("\u{113CC}".."\u{113D5}",
                       "TULU-TIGALARI SIGN ANUSVARA..TULU-TIGALARI DOUBLE DANDA")
    assert_unicode_age("\u{113D7}".."\u{113D8}",
                       "TULU-TIGALARI SIGN OM PUSHPIKA..TULU-TIGALARI SIGN SHRII PUSHPIKA")
    assert_unicode_age("\u{113E1}".."\u{113E2}",
                       "TULU-TIGALARI VEDIC TONE SVARITA..TULU-TIGALARI VEDIC TONE ANUDATTA")
    assert_unicode_age("\u{116D0}".."\u{116E3}",
                       "MYANMAR PAO DIGIT ZERO..MYANMAR EASTERN PWO KAREN DIGIT NINE")
    assert_unicode_age("\u{11BC0}".."\u{11BE1}",
                       "SUNUWAR LETTER DEVI..SUNUWAR SIGN PVO")
    assert_unicode_age("\u{11BF0}".."\u{11BF9}",
                       "SUNUWAR DIGIT ZERO..SUNUWAR DIGIT NINE")
    assert_unicode_age("\u{11F5A}",
                       "KAWI SIGN NUKTA")
    assert_unicode_age("\u{13460}".."\u{143FA}",
                       "EGYPTIAN HIEROGLYPH-13460..EGYPTIAN HIEROGLYPH-143FA")
    assert_unicode_age("\u{16100}".."\u{16139}",
                       "GURUNG KHEMA LETTER A..GURUNG KHEMA DIGIT NINE")
    assert_unicode_age("\u{16D40}".."\u{16D79}",
                       "KIRAT RAI SIGN ANUSVARA..KIRAT RAI DIGIT NINE")
    assert_unicode_age("\u{18CFF}",
                       "KHITAN SMALL SCRIPT CHARACTER-18CFF")
    assert_unicode_age("\u{1CC00}".."\u{1CCF9}",
                       "UP-POINTING GO-KART..OUTLINED DIGIT NINE")
    assert_unicode_age("\u{1CD00}".."\u{1CEB3}",
                       "BLOCK OCTANT-3..BLACK RIGHT TRIANGLE CARET")
    assert_unicode_age("\u{1E5D0}".."\u{1E5FA}",
                       "OL ONAL LETTER O..OL ONAL DIGIT NINE")
    assert_unicode_age("\u{1E5FF}",
                       "OL ONAL ABBREVIATION SIGN")
    assert_unicode_age("\u{1F8B2}".."\u{1F8BB}",
                       "RIGHTWARDS ARROW WITH LOWER HOOK..SOUTH WEST ARROW FROM BAR")
    assert_unicode_age("\u{1F8C0}".."\u{1F8C1}",
                       "LEFTWARDS ARROW FROM DOWNWARDS ARROW..RIGHTWARDS ARROW FROM DOWNWARDS ARROW")
    assert_unicode_age("\u{1FA89}",
                       "HARP")
    assert_unicode_age("\u{1FA8F}",
                       "SHOVEL")
    assert_unicode_age("\u{1FABE}",
                       "LEAFLESS TREE")
    assert_unicode_age("\u{1FAC6}",
                       "FINGERPRINT")
    assert_unicode_age("\u{1FADC}",
                       "ROOT VEGETABLE")
    assert_unicode_age("\u{1FADF}",
                       "SPLATTER")
    assert_unicode_age("\u{1FAE9}",
                       "FACE WITH BAGS UNDER EYES")
    assert_unicode_age("\u{1FBCB}".."\u{1FBEF}",
                       "WHITE CROSS MARK..TOP LEFT JUSTIFIED LOWER RIGHT QUARTER BLACK CIRCLE")
  end

  UnicodeAgeRegexps = Hash.new do |h, age|
    h[age] = [/\A\p{age=#{age}}+\z/u, /\A\P{age=#{age}}+\z/u].freeze
  end

  def assert_unicode_age(char, mesg = nil, matches: @matches, unmatches: @unmatches)
    if Range === char
      char = char.to_a.join("")
    end

    matches.each do |age|
      pos, neg = UnicodeAgeRegexps[age]
      assert_match(pos, char, mesg)
      assert_not_match(neg, char, mesg)
    end

    unmatches.each do |age|
      pos, neg = UnicodeAgeRegexps[age]
      assert_not_match(pos, char, mesg)
      assert_match(neg, char, mesg)
    end
  end

  MatchData_A = eval("class MatchData_\u{3042} < MatchData; self; end")

  def test_matchdata
    a = "haystack".match(/hay/)
    b = "haystack".match(/hay/)
    assert_equal(a, b, '[ruby-core:24748]')
    h = {a => 42}
    assert_equal(42, h[b], '[ruby-core:24748]')
=begin
    assert_match(/#<TestRegexp::MatchData_\u{3042}:/, MatchData_A.allocate.inspect)
=end

    h = /^(?<@time>\d+): (?<body>.*)/.match("123456: hoge fuga")
    assert_equal("123456", h["@time"])
    assert_equal("hoge fuga", h["body"])
  end

  def test_matchdata_large_capture_groups_stack
    env = {"RUBY_THREAD_MACHINE_STACK_SIZE" => (256 * 1024).to_s}
    assert_separately([env], <<~'RUBY')
      n = 20000
      require "rbconfig/sizeof"
      stack = RubyVM::DEFAULT_PARAMS[:thread_machine_stack_size]
      size = RbConfig::SIZEOF["long"]
      required = (n + 1) * 4 * size
      if !stack || stack == 0 || stack >= required
        omit "thread machine stack size not reduced (#{stack}:#{required})"
      end

      inspect = Thread.new do
        str = "\u{3042}" * n
        m = Regexp.new("(.)" * n).match(str)
        assert_not_nil(m)
        assert_equal([n - 1, n], m.offset(n))
        m.inspect
      end.value

      assert_include(inspect, "MatchData")
    RUBY
  end

  def test_match_integer_at
    m = /(\d{4})(\d{2})(\d{2})/.match("20260308")
    assert_equal(20260308, m.integer_at(0))
    assert_equal(2026,     m.integer_at(1))
    assert_equal(3,        m.integer_at(2))
    assert_equal(8,        m.integer_at(3))
    assert_equal(nil,      m.integer_at(4))
    assert_equal(8,        m.integer_at(-1))
    assert_equal(3,        m.integer_at(-2))
    assert_equal(2026,     m.integer_at(-3))
    assert_equal(nil,      m.integer_at(-4))

    re = /[a-z]+|(\d+)/
    assert_equal(123, re.match("123").integer_at(1))
    assert_equal(nil, re.match("abc").integer_at(1))

    # A matched capture without digits is 0, like String#to_i
    assert_equal(0, /(\w+)/.match("foo").integer_at(1))
    assert_equal(0, /(\d*)/.match("foo").integer_at(1))
    assert_equal(0, /(\w+)/.match("_1").integer_at(1))
    assert_equal(0, /(\w+)/.match("0x").integer_at(1, 0))
  end

  def test_match_integer_at_name
    m = /(?<y>\d{4})(?<m>\d{2})(?<d>\d{2})/.match("20260308")
    assert_equal(2026,     m.integer_at("y"))
    assert_equal(3,        m.integer_at("m"))
    assert_equal(8,        m.integer_at("d"))
  end

  def test_match_integer_at_base
    assert_equal(91, /\w+/.match("111").integer_at(0, 9))
    assert_equal(10_0000, /\w+/.match("10_0000").integer_at(0))
    assert_equal(0d1_0000, /\w+/.match("01_0000").integer_at(0))
    assert_equal(0o1_0000, /\w+/.match("01_0000").integer_at(0, 0))
    assert_equal(0b1_0000, /\w+/.match("0b1_0000").integer_at(0, 0))
    assert_equal(0o1_0000, /\w+/.match("0o1_0000").integer_at(0, 0))
    assert_equal(0d1_0000, /\w+/.match("0d1_0000").integer_at(0, 0))
    assert_equal(0x1_0000, /\w+/.match("0x1_0000").integer_at(0, 0))
  end

  def test_match_integer_at_empty_capture
    # An empty capture must not parse bytes after it, even when those bytes
    # form a 0x/0b/0o/0d prefix for the requested base. [Bug #NNNNN]
    assert_equal(0, /(?<h>[g-z]*)/.match("0xff").integer_at(:h, 16))
    assert_equal(0, /(?<b>[2-9]*)/.match("0b11").integer_at(:b, 2))
    assert_equal(0, /(?<o>[89]*)/.match("0o17").integer_at(:o, 8))
    assert_equal(0, /x(?<d>[a-z]*)/.match("x0d42").integer_at(:d))
  end

  def test_regexp_popped
    EnvUtil.suppress_warning do
      assert_nothing_raised { eval("a = 1; /\#{ a }/; a") }
      assert_nothing_raised { eval("a = 1; /\#{ a }/o; a") }
    end
  end

  def test_invalid_fragment
    bug2547 = '[ruby-core:27374]'
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_warning(/unknown escape sequence/) {assert_match(eval('/#{"\\\\"}y/'), "y", bug2547)}
    else
      assert_raise(SyntaxError, bug2547) do
        assert_warning(/ignored/) {eval('/#{"\\\\"}y/')}
      end
    end
  end


  def assert_regexp_literal_error(message, code, at, length)
    error = assert_raise(SyntaxError) { eval(code) }
    assert_match(message, error.message.b)
    lines = error.message.b.lines(chomp: true)
    code_index = lines.index {|line| line.end_with?(code.lines.last) }
    caret = lines[code_index + 1].match(/\^~*/)
    column = caret.begin(0) - (lines[code_index].size - code.lines.last.size)
    assert_equal([code.lines.last.index(at), length], [column, caret[0].size], error.message)
  end

  def test_regexp_literal_written_text_with_interpolations
    omit "Onigmo checks the fragments" unless Ruby::REGEXP_ENGINE == "naraku"
    utf_8 = "# encoding: utf-8\n"
    assert_regexp_literal_error(/invalid escaped byte sequence/, utf_8 + 'x = 1; /#{x}\xff/', '\xff', 4)
    assert_regexp_literal_error(/invalid escaped byte sequence/, utf_8 + 'x = 1; /[#{x}\xff]/', '\xff', 4)
    assert_regexp_literal_error(/non-ASCII Unicode escape sequence in non-Unicode encoding/,
                                "# encoding: us-ascii\n" + 'x = 1; /\u{3042}#{x}\x80/', '3042', 4)
    assert_regexp_literal_error(/non-ASCII Unicode escape sequence in non-Unicode encoding/,
                                'x = 1; /\u{3042}#{x}/n', '3042', 4)
    assert_nothing_raised { eval(utf_8 + 'proc { x = 1; /\xA4\xA2#{x}/e }') }
    assert_nothing_raised { eval(utf_8 + 'proc { x = 1; /#{x} # \xff/x }') }
    assert_nothing_raised { eval(utf_8 + 'proc { x = 1; /(?# #{x} \xff)/ }') }
    assert_raise(RegexpError) { eval('x = 1; /(#{x}/') }
  end

  def test_regexp_literal_values_of_interpolations_cut_written_text
    omit "Onigmo checks the fragments" unless Ruby::REGEXP_ENGINE == "naraku"
    utf_8 = "# encoding: utf-8\n"
    assert_regexp_literal_error(/incomplete escaped byte sequence/, utf_8 + '/\xE3#{"\\\\x81\\\\x82"}/', '\xE3', 4)
    assert_regexp_literal_error(/incomplete escaped byte sequence/,
                                utf_8 + 'x = 1; /#{x}\xE3#{"\\\\x81\\\\x82"}/', '\xE3', 4)
    assert_nothing_raised { eval('proc { x = 1; /#{x}#{"\\\\xZZ"}/ }') }
    assert_nothing_raised { eval('proc { /(#{"a#{"b"}"}/ }') }
    assert_raise(RegexpError) { eval('/(#{"a#{"b"}"}/') }
  end

  def test_regexp_literal_with_known_values
    omit "Onigmo checks the fragments" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_regexp_literal_error(/unterminated group/, '/(#{"a"}/', '/(#{"a"}/', 9)
    assert_regexp_literal_error(/incomplete \\x escape sequence/, '/a#{"\\\\xZZ"}/', '/a#{"\\\\xZZ"}/', 13)
    assert_regexp_literal_error(/invalid escaped byte sequence/,
                                "# encoding: us-ascii\n" + '/\x80#{"\u{3042}"}/', '/\x80#{"\u{3042}"}/', 19)
  end

  def test_regexp_literal_encoding_with_known_values
    omit "Onigmo gives the known values other encodings" unless Ruby::REGEXP_ENGINE == "naraku"
    us_ascii = "# encoding: us-ascii\n"
    assert_equal(Encoding::UTF_8, eval(us_ascii + '/a#{"\u{3042}"}/').encoding)
    assert_equal(Encoding::UTF_8, eval(us_ascii + '/#{"\u{3042}"}\p{Hiragana}/').encoding)
    assert_equal(Encoding::ASCII_8BIT, eval(us_ascii + '/\x80#{"a"}/').encoding)
    assert_equal(Encoding::ASCII_8BIT, eval(us_ascii + '/#{"\x80"}/').encoding)

    utf_8 = "# encoding: utf-8\n"
    assert_equal(Encoding::UTF_8, eval(utf_8 + '/#{"\u{3042}"}/e').encoding)
    assert_equal(Encoding::UTF_8, eval(utf_8 + 'x = "\u{3042}"; /#{x}/e').encoding)
    assert_equal(Encoding::UTF_8, eval(utf_8 + '/a#{"\u{3042}"}/s').encoding)
    assert_equal(Encoding::UTF_8, eval(utf_8 + 'x = "\u{3042}"; /a#{x}/s').encoding)
    assert_raise(SyntaxError) { eval(utf_8 + '/#{"\u{3042}"}/n') }
    assert_raise(RegexpError) { eval(utf_8 + 'x = "\u{3042}"; /#{x}/n') }

    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/a#{"b"}/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + 'x = "b"; /a#{x}/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/#{"a"}/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + 'x = "a"; /#{x}/e').encoding)
    assert_equal(Encoding::Windows_31J, eval(utf_8 + '/a#{"b"}/s').encoding)
  end

  def test_regexp_literal_encoding_with_runtime_values
    omit "Onigmo preprocesses each part" unless Ruby::REGEXP_ENGINE == "naraku"
    us_ascii = "# encoding: us-ascii\n" + 'u = "\u{3042}"; '
    assert_equal(Encoding::UTF_8, eval(us_ascii + '/#{u}\p{Hiragana}/').encoding)
    assert_equal(Encoding::UTF_8, eval(us_ascii + '/#{u}\xE3\x81\x82/').encoding)
    assert_equal(Encoding::UTF_8, eval(us_ascii + '/a#{u}/').encoding)
    assert_raise_with_message(RegexpError, /invalid escaped byte sequence/) { eval(us_ascii + '/\x80#{u}/') }

    utf_8 = "# encoding: utf-8\n"
    assert_raise(Encoding::CompatibilityError) do
      eval(utf_8 + "x = \"\u{3042}\".encode(\"EUC-JP\"); /\u{e9}\#{x}/")
    end
    assert_equal(Encoding::EUC_JP, eval(utf_8 + 'x = "\u{3042}".encode("EUC-JP"); /a#{x}/').encoding)

    x = "b"
    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/#{x}a/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/#{x}/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/a#{x}/e').encoding)
    assert_equal(Encoding::EUC_JP, eval(utf_8 + '/#{"c"}#{x}/e').encoding)
    assert_equal(Encoding::Windows_31J, eval(utf_8 + '/#{x}a/s').encoding)
    assert_equal(Encoding::UTF_8, eval(utf_8 + '/#{"\u{3042}"}#{x}/e').encoding)
    assert_equal(Encoding::US_ASCII, eval(utf_8 + '/#{x}a/n').encoding)
  end

  def test_regexp_literal_written_text_differs_from_encoding_option
    utf_8 = "# encoding: utf-8\n"
    assert_raise_with_message(SyntaxError, /regexp encoding option 'e' differs from source encoding 'UTF-8'/) do
      eval(utf_8 + "/\u{e9}\#{\"a\"}/e")
    end
    assert_raise_with_message(SyntaxError, /regexp encoding option 'e' differs from source encoding 'UTF-8'/) do
      eval(utf_8 + "x = 1; /\u{e9}\#{x}/e")
    end
  end

  def test_regexp_literal_non_escaped_non_ascii_with_n
    error = assert_raise(SyntaxError) { eval("# encoding: utf-8\n/\u{e9}(/n") }
    assert_match(%r{/\.\.\./n has a non escaped non ASCII character in non ASCII-8BIT script}, error.message)
    assert_not_match(/unterminated group|unmatched parenthesis/, error.message)
  end

  def test_regexp_literal_after_invalid_character
    omit "Onigmo checks the pattern after an invalid character" unless Ruby::REGEXP_ENGINE == "naraku"
    error = assert_raise(SyntaxError) { eval("# encoding: utf-8\n/\xE3\x81(/".force_encoding("UTF-8")) }
    assert_not_match(/unterminated group|unmatched parenthesis/, error.message)
  end

  def test_dup_warn
    assert_warning(/duplicated/) { Regexp.new('[\u3042\u3043\u3042]') }
    assert_warning(/duplicated/) { Regexp.new('[\u3042\u3043\u3043]') }
    assert_warning(/\A\z/) { Regexp.new('[\u3042\u3044\u3043]') }
    assert_warning(/\A\z/) { Regexp.new('[\u3042\u3045\u3043]') }
    assert_warning(/\A\z/) { Regexp.new('[\u3042\u3045\u3044]') }
    assert_warning(/\A\z/) { Regexp.new('[\u3042\u3045\u3043-\u3044]') }
    assert_warning(/duplicated/) { Regexp.new('[\u3042\u3045\u3042-\u3043]') }
    assert_warning(/duplicated/) { Regexp.new('[\u3042\u3045\u3044-\u3045]') }
    assert_warning(/\A\z/) { Regexp.new('[\u3042\u3046\u3044]') }
    assert_warning(/duplicated/) { Regexp.new('[\u1000-\u2000\u3042-\u3046\u3044]') }
    assert_warning(/duplicated/) { Regexp.new('[\u3044\u3041-\u3047]') }
    assert_warning(/duplicated/) { Regexp.new('[\u3042\u3044\u3046\u3041-\u3047]') }

    bug7471 = '[ruby-core:50344]'
    assert_warning('', bug7471) { Regexp.new('[\D]') =~ "\u3042" }

    bug8151 = '[ruby-core:53649]'
    assert_warning(/\A\z/, bug8151) { Regexp.new('(?:[\u{33}])').to_s }

    assert_warning(%r[/.*/\Z]) { Regexp.new("[\n\n]") }
  end

  def test_property_warn
    assert_in_out_err('-w', 'x=/\p%s/', [], %r"warning: (?:invalid Unicode Property \\p|unknown escape sequence): /\\p%s/")
  end

  def test_warning_of_pattern_by_verbose_level
    src = 'Regexp.new("a]b"); Regexp.new("[aa]"); Regexp.new("\\\\q")'
    bracket = %r"warning: (?:literal `\]` outside character class|regular expression has '\]' without escape): /a\]b/\z"
    assert_in_out_err(%w[-W0], src, [], [])
    assert_in_out_err(%w[-W1], src) do |stdout, stderr|
      assert_equal(1, stderr.size, stderr.inspect)
      assert_match(bracket, stderr[0])
    end
    assert_in_out_err(%w[-W2], src) do |stdout, stderr|
      assert_equal(3, stderr.size, stderr.inspect)
      assert_match(bracket, stderr[0])
      assert_match(%r"warning: character class has duplicated range: /\[aa\]/\z", stderr[1])
      assert_match(%r"warning: (?:unknown escape sequence|Unknown escape \\q is ignored): /\\q/\z", stderr[2])
    end
  end

  def test_warning_of_long_pattern
    assert_operator(EnvUtil.verbose_warning { Regexp.new("a" * 100_000 + "]") }.bytesize, :<, 512)
    omit "Onigmo leaves out a long pattern" unless Ruby::REGEXP_ENGINE == "naraku"
    bracket = "literal `]` outside character class: "
    assert_warning(/: #{Regexp.quote(bracket)}\/#{"a" * 253}\]\/\n\z/) { Regexp.new("a" * 253 + "]") }
    assert_warning(/: #{Regexp.quote(bracket)}\/#{"a" * 252}\.\.\.\n\z/) { Regexp.new("a" * 254 + "]") }
    assert_warning(/: #{Regexp.quote(bracket)}\/\]#{"\\\\n" * 125}\.\.\.\n\z/) { Regexp.new("]" + "\n" * 200) }
    assert_warning(/: #{Regexp.quote(bracket)}\/#{"a" * 252}\.\.\.\n\z/) { eval("/" + "a" * 300 + "]/") }
  end

  def test_no_warning_message_without_verbose
    assert_separately(%w[-W0], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      Regexp.new("]" * 200_000)
    end;
  end

  def test_invalid_escape_error
    bug3539 = '[ruby-core:31048]'
    error = assert_raise(SyntaxError) {eval('/\x/', nil, bug3539)}
    assert_match(/invalid hex escape/, error.message)
    assert_equal(1, error.message.scan(/.*invalid .*escape.*/i).size, bug3539)
  end

  def test_parse_y_error_of_property_name
    assert_in_out_err(%w[--parser=parse.y], "x = 1\np(/\\p{Foo}/)\n", [], /-:2: invalid character property name/)
  end

  def test_parse_y_error_position_in_pattern
    omit "parse.y compiles the pattern without Naraku" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_in_out_err(%w[--parser=parse.y], "x = /a)\nb/\n", [], /-:1: unmatched close parenthesis/)
    assert_in_out_err(%w[--parser=parse.y], "x = 1\ny = /ab(c/\n") do |stdout, stderr|
      assert_match(/-:2: unterminated group/, stderr[0])
      assert_equal(["y = /ab(c/", "       ^"], stderr[1, 2])
    end
  end

  def test_parse_y_warning_of_pattern
    omit "parse.y compiles the pattern without Naraku" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_in_out_err(%w[-W0 --parser=parse.y], "p(/a**/)\n", ["/a**/"], [])
    assert_in_out_err(%w[-W1 --parser=parse.y], "p(/a**/)\n", ["/a**/"], ["-:1: warning: redundant nested quantifier: /a**/"])
    assert_in_out_err(%w[-W2 --parser=parse.y], "p(/a**/)\n", ["/a**/"], ["-:1: warning: redundant nested quantifier: /a**/"])
  end

  def test_regexp_feature_set
    omit "Onigmo ignores the magic comment regexp_feature_set" unless Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        $VERBOSE = nil
        strict = "# regexp_feature_set: strict_escapes\n"
        assert_raise(SyntaxError) { eval(strict + '/\q/') }
        assert_raise(RegexpError) { eval(strict + 'Regexp.new("\\\\q")') }
        assert_raise(RegexpError) { eval(strict + '"q".match("\\\\q")') }
        assert_raise(RegexpError) { eval(strict + 'x = "\\\\q"; /#{x}/') }
        assert_nothing_raised { eval(strict + 'eval("/\\\\q/")') }
        assert_nothing_raised { eval("# regexp_feature_set: 4.1,-strict_escapes\n" + '/\q/') }
        assert_nothing_raised { eval("# regexp_feature_set: none\n" + '/\q/') }
        assert_raise(SyntaxError) { eval("# regexp_feature_set: none,possessive_intervals,strict_escapes\n" + '/\q/') }
        assert_nothing_raised { eval('/[[a]-z]/') }
        assert_raise(SyntaxError) { eval("# regexp_feature_set: strict_class_ranges\n" + '/[[a]-z]/') }
        assert_raise(SyntaxError) { eval("# regexp_feature_set: 4.1\n" + '/[[a]-z]/') }

        names = "# regexp_feature_set: character_names\n".encode("UTF-8")
        assert_equal(0, eval(names + '/\N{LATIN SMALL LETTER A}/') =~ "a")
        assert_nil(Regexp.new('\N{LATIN SMALL LETTER A}'.encode("UTF-8")) =~ "a")
        root = RubyVM::AbstractSyntaxTree.parse(names + '/\N{LATIN SMALL LETTER A}/')
        assert_equal(0, root.children[2].children[0] =~ "a")

        re = eval(strict + "/a/")
        assert_equal(["a", 0, "/a/", "(?-mix:a)"], [re.source, re.options, re.inspect, re.to_s])
        assert_not_equal(/a/, re)
        assert_not_equal(/a/.hash, re.hash)
        assert_equal(re, re.dup)
        assert_equal(re.hash, re.dup.hash)
        assert_equal(re, re.clone)
        assert_equal(re, Regexp.new(re))
        assert_equal(re, Marshal.load(Marshal.dump(re)))
        assert_equal(/a/, Marshal.load(Marshal.dump(/a/)))
        assert_same(re, Regexp.union(re))
        assert_equal(re, eval(strict + 'Regexp.union("a")'))
        iseq = RubyVM::InstructionSequence.compile(strict + "/a/")
        assert_equal(re, RubyVM::InstructionSequence.load_from_binary(iseq.to_binary).eval)

        assert_equal(/(?-mix:a)|(?-mix:b)/, Regexp.union(re, /b/))
        assert_equal(/(?-mix:a)/, /#{re}/)
        _q = Regexp.new('\q')
        assert_raise(RegexpError) { eval(strict + "Regexp.union(_q, /b/)") }
        assert_raise(RegexpError) { eval(strict + '/#{_q}/') }

        assert_warning(/invalid value for regexp_feature_set: 4\.0/) { eval("# regexp_feature_set: 4.0\n/a/") }
        assert_warning(/invalid value for regexp_feature_set: -none/) { eval("# regexp_feature_set: -none\n/a/") }
        assert_warning(/'regexp_feature_set' is ignored after any tokens/) { eval("1\n# regexp_feature_set: strict_escapes\n/a/") }
      end;
    end
  end

  def test_regexp_feature_set_in_string_methods
    omit "Onigmo ignores the magic comment regexp_feature_set" unless Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        consistent = "# regexp_feature_set: unicode_consistent\n"
        kana = "\u{FF76 FF9E}".encode("Shift_JIS")
        assert_equal([kana], eval(consistent + "kana.grapheme_clusters"))
        assert_equal(kana.chars, eval(consistent + "kana.grapheme_clusters(unicode_consistent: false)"))
        assert_equal(kana.chars, kana.grapheme_clusters)
        sj = "\u{FF41}".encode("Shift_JIS")
        assert_equal(sj.upcase(:unicode_consistent), eval(consistent + "sj.upcase"))
        assert_not_equal(sj.upcase(:unicode_consistent), sj.upcase)
      end;
    end
  end

  def test_regexp_feature_set_of_callers
    omit "Onigmo ignores the magic comment regexp_feature_set" unless Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        consistent = "# regexp_feature_set: unicode_consistent\n"
        kana = "\u{FF76 FF9E}".encode("Shift_JIS")
        sj = "\u{FF41}".encode("Shift_JIS")
        want = sj.upcase(:unicode_consistent)
        assert_not_equal(want, sj.upcase)

        e = eval(consistent + "kana.each_grapheme_cluster")
        assert_equal([kana], e.to_a)
        assert_equal(1, e.size)
        assert_equal([kana], e.each.to_a)
        assert_equal([kana], e.dup.to_a)
        assert_equal(kana, e.next)
        e = kana.each_grapheme_cluster
        assert_equal([kana.chars, 2, kana[0]], eval(consistent + "[e.to_a, e.size, e.next]"))
        assert_equal(kana.chars, eval(consistent + "kana.to_enum(:each_grapheme_cluster)").to_a)
        e = kana.to_enum(:each_grapheme_cluster)
        assert_equal([kana], eval(consistent + "e.to_a"))
        assert_equal([sj.upcase], eval(consistent + "[sj].map").each(&:upcase))
        e = [sj].map
        assert_equal([want], eval(consistent + "e.each(&:upcase)"))

        assert_equal(want, eval(consistent + "sj.then(&:upcase)"))
        assert_equal(want, eval(consistent + "sj.then { _1.upcase }"))
        assert_equal([want], eval(consistent + "[sj].map(&:upcase)"))
        assert_equal(want, eval(consistent + "sj.send(:upcase)"))
        assert_equal(want, eval(consistent + "sj.public_send(:upcase)"))
        assert_equal(want, eval(consistent + "sj.method(:upcase).call"))

        eval("def yield_it(x) = yield(x)")
        assert_equal(sj.upcase, eval(consistent + "yield_it(sj, &:upcase)"))
        assert_equal(want, eval(consistent + "yield_it(sj) { _1.upcase }"))
      end;
    end
  end

  def test_regexp_feature_set_on_onigmo
    omit "Naraku reads the magic comment regexp_feature_set" if Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        re = eval("# regexp_feature_set: 4.1\n/a/")
        assert_equal(/a/, re)
        assert_equal(Marshal.dump(/a/), Marshal.dump(re))
        assert_warning("") { eval("# regexp_feature_set: nope\n/a/") }
      end;
    end
  end

  def test_unicode_consistent
    assert_raise(ArgumentError) { Regexp.new("a", unicode_consistent: nil) }
    assert_raise(ArgumentError) { Regexp.new("a", unicode_consistent: 1) }
    assert_equal(false, /a/.unicode_consistent)
    assert_equal(false, Regexp.new("a", unicode_consistent: false).unicode_consistent)
    assert_not_respond_to(/a/, :unicode_consistent=)
  end

  def test_unicode_consistent_on_naraku
    omit "Onigmo ignores unicode_consistent" unless Ruby::REGEXP_ENGINE == "naraku"
    kana = "\u{FF76 FF9E}".encode("Shift_JIS")
    src = '\A\X\z'.encode("Shift_JIS")
    re = Regexp.new(src, unicode_consistent: true)
    assert_equal(true, re.unicode_consistent)
    assert_match(re, kana)
    assert_no_match(Regexp.new(src), kana)
    assert_equal([src, 0], [re.source, re.options])
    assert_not_equal(Regexp.new(src), re)
    assert_equal(Regexp.new(src, unicode_consistent: true), re)
    assert_equal(Regexp.new(src, unicode_consistent: true).hash, re.hash)
    assert_equal(re, re.dup)
    assert_equal(re, Regexp.new(re))
    assert_equal(re, Marshal.load(Marshal.dump(re)))
    re = Regexp.new(re, unicode_consistent: false)
    assert_equal(false, re.unicode_consistent)
    assert_no_match(re, kana)
  end

  def test_unicode_consistent_on_onigmo
    omit "Naraku has unicode_consistent" if Ruby::REGEXP_ENGINE == "naraku"
    re = Regexp.new("a", unicode_consistent: true)
    assert_equal(false, re.unicode_consistent)
    assert_equal(/a/, re)
  end

  def test_regexp_feature_set_and_unicode_consistent
    omit "Onigmo ignores the magic comment regexp_feature_set" unless Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        consistent = "# regexp_feature_set: unicode_consistent\n"
        assert_equal(true, eval(consistent + '/a/').unicode_consistent)
        assert_equal(true, eval(consistent + 'Regexp.new("a")').unicode_consistent)
        assert_equal(false, eval(consistent + 'Regexp.new("a", unicode_consistent: false)').unicode_consistent)
        assert_equal(eval(consistent + '/a/'), Regexp.new("a", unicode_consistent: true))

        strict = "# regexp_feature_set: strict_escapes\n"
        assert_raise(RegexpError) { eval(strict + 'Regexp.new("\\\\q", unicode_consistent: true)') }
        re = Regexp.new(eval(strict + '/a/'), unicode_consistent: true)
        assert_equal(eval(strict + 'Regexp.new("a", unicode_consistent: true)'), re)
        assert_not_equal(Regexp.new("a", unicode_consistent: true), re)
      end;
    end
  end

  def test_raw_hyphen_and_tk_char_type_after_range
    bug6853 = '[ruby-core:47115]'
    # use Regexp.new instead of literal to ignore a parser warning.
    re = assert_warning(/without escape|literal `-` in character class/) {Regexp.new('[0-1-\\s]')}
    check(re, [' ', '-'], ['2', 'a'], bug6853)
  end

  def test_error_message_on_failed_conversion
    bug7539 = '[ruby-core:50733]'
    assert_equal false, /x/=== 42
    assert_raise_with_message(TypeError, 'no implicit conversion of Integer into String', bug7539) {
      Regexp.quote(42)
    }
  end

  def test_conditional_expression
    bug8583 = '[ruby-dev:47480] [Bug #8583]'

    conds = {"xy"=>true, "yx"=>true, "xx"=>false, "yy"=>false}
    assert_match_each(/\A((x)|(y))(?(2)y|x)\z/, conds, bug8583)
    assert_match_each(/\A((?<x>x)|(?<y>y))(?(<x>)y|x)\z/, conds, bug8583)

    bug12418 = '[ruby-core:75694] [Bug #12418]'
    assert_raise(RegexpError, bug12418){ Regexp.new('(0?0|(?(5)||)|(?(5)||))?') }
  end

  def test_quick_search
    assert_match_at('(?i) *TOOKY', 'Mozilla/5.0 (Linux; Android 4.0.3; TOOKY', [[34, 40]])   # Issue #120
  end

  def test_ss_in_look_behind
    assert_match_at("(?i:ss)", "ss", [[0, 2]])
    assert_match_at("(?i:ss)", "Ss", [[0, 2]])
    assert_match_at("(?i:ss)", "SS", [[0, 2]])
    assert_match_at("(?i:ss)", "\u017fS", [[0, 2]])  # LATIN SMALL LETTER LONG S
    assert_match_at("(?i:ss)", "s\u017f", [[0, 2]])
    assert_match_at("(?i:ss)", "\u00df", [[0, 1]])   # LATIN SMALL LETTER SHARP S
    assert_match_at("(?i:ss)", "\u1e9e", [[0, 1]])   # LATIN CAPITAL LETTER SHARP S
    assert_match_at("(?i:xssy)", "xssy", [[0, 4]])
    assert_match_at("(?i:xssy)", "xSsy", [[0, 4]])
    assert_match_at("(?i:xssy)", "xSSy", [[0, 4]])
    assert_match_at("(?i:xssy)", "x\u017fSy", [[0, 4]])
    assert_match_at("(?i:xssy)", "xs\u017fy", [[0, 4]])
    assert_match_at("(?i:xssy)", "x\u00dfy", [[0, 3]])
    assert_match_at("(?i:xssy)", "x\u1e9ey", [[0, 3]])
    assert_match_at("(?i:\u00df)", "ss", [[0, 2]])
    assert_match_at("(?i:\u00df)", "SS", [[0, 2]])
    assert_match_at("(?i:[\u00df])", "ss", [[0, 2]])
    assert_match_at("(?i:[\u00df])", "SS", [[0, 2]])
    assert_match_at("(?i)(?<!ss)\u2728", "qq\u2728", [[2, 3]])     # Issue #92
    assert_match_at("(?i)(?<!xss)\u2728", "qq\u2728", [[2, 3]])
  end

  def test_options_in_look_behind
    assert_nothing_raised {
      assert_match_at("(?<=(?i)ab)cd", "ABcd", [[2,4]])
      assert_match_at("(?<=(?i:ab))cd", "ABcd", [[2,4]])
      assert_match_at("(?<!(?i)ab)cd", "aacd", [[2,4]])
      assert_match_at("(?<!(?i:ab))cd", "aacd", [[2,4]])

      assert_not_match("(?<=(?i)ab)cd", "ABCD")
      assert_not_match("(?<=(?i:ab))cd", "ABCD")
      assert_not_match("(?<!(?i)ab)cd", "ABcd")
      assert_not_match("(?<!(?i:ab))cd", "ABcd")
    }
  end

  def test_quantifier_reduction
    assert_equal('aa', eval('/(a+?)*/').match('aa')[0])
    assert_equal('aa', eval('/(?:a+?)*/').match('aa')[0])

    quantifiers = %w'? * + ?? *? +?'
    quantifiers.product(quantifiers) do |q1, q2|
      EnvUtil.suppress_warning do
        r1 = eval("/(a#{q1})#{q2}/").match('aa')[0]
        r2 = eval("/(?:a#{q1})#{q2}/").match('aa')[0]
        assert_equal(r1, r2)
      end
    end
  end

  def test_quantifier_with_zero_upper
    check(/a{0}(?:a$|b)/, [["b", "ab"]])
    check(/a{0,0}?(?:a$|b)/, [["b", "ab"]])
    check(/a{,0}?(?:a$|b)/, [["b", "ab"]])
    check(/(?:xa){0,0}?(?:xa$|b)/, [["b", "xab"]])
    check(/\Aa{0,0}?(?:a$|b)/, [], %w(ab))
    assert_equal(["b", nil], /(a){0,0}?(?:a$|b)/.match("ab").to_a)

    # [Bug #22606]
    assert_nil(/\Ax{0,0}?x\z/.match("xx"))
    assert_nil(/\A(\w){0,0}?\w\z/.match("ab"))
    assert_nil(/\A(?:ab){0,0}?ab\z/.match("abab"))
    assert_equal([""], /(?:x{0,0}?a+?)?/.match("").to_a)
    assert_equal(["", nil], /(a)\1{0,0}?|$/.match("").to_a)
    assert_equal([""], /(?:ab{0,0}?)*/.match("x").to_a)
  end

  def test_once
    pr1 = proc{|i| /#{i}/o}
    assert_equal(/0/, pr1.call(0))
    assert_equal(/0/, pr1.call(1))
    assert_equal(/0/, pr1.call(2))
  end

  def test_once_implicit_match
    assert_separately(["-W0"], <<~'RUBY')
      count = 0
      matches = []
      ["a", "b", "a"].each do |line|
        $_ = line
        if /#{count += 1; "a"}/o
          matches << $&
        end
      end
      assert_equal(1, count)
      assert_equal(["a", "a"], matches)

      matches = ["a", "b"].map do |line|
        $_ = line
        /#{"a"}/o ? true : false
      end
      assert_equal([true, false], matches)
    RUBY
  end

  def test_once_constant_interpolation
    # A /o regexp whose interpolation folds to a constant must build a Regexp,
    # not resurrect it as a String.  The peephole optimizer rewrites
    # "dupstring str; toregexp" into a single literal-push instruction; that
    # instruction must become putobject (not keep dupstring).
    assert_separately([], <<~'RUBY')
      def m; /#{"a"}#{"b"}/o; end
      assert_equal(/ab/, m)
      assert_equal(/ab/, m)
      assert_predicate(m, :frozen?)
      assert_equal(/a/i, eval('/#{"a"}/io'))
      assert_equal(0, ("ab" =~ /#{"a"}/o))
    RUBY
  end

  def test_once_recursive
    pr2 = proc{|i|
      if i > 0
        /#{pr2.call(i-1).to_s}#{i}/
      else
        //
      end
    }
    assert_equal(/(?-mix:(?-mix:(?-mix:)1)2)3/, pr2.call(3))
  end

  def test_once_multithread
    m = Thread::Mutex.new
    pr3 = proc{|i|
      /#{m.unlock; sleep 0.5; i}/o
    }
    ary = []
    n = 0
    th1 = Thread.new{m.lock; ary << pr3.call(n+=1)}
    th2 = Thread.new{m.lock; ary << pr3.call(n+=1)}
    th1.join; th2.join
    assert_equal([/1/, /1/], ary)
  end

  def test_once_escape
    pr4 = proc{|i|
      catch(:xyzzy){
        /#{throw :xyzzy, i}/o =~ ""
        :ng
      }
    }
    assert_equal(0, pr4.call(0))
    assert_equal(1, pr4.call(1))
  end

  def test_eq_tilde_can_be_overridden
    assert_separately([], <<-RUBY)
      class Regexp
        undef =~
        def =~(str)
          "foo"
        end
      end

      assert_equal("foo", // =~ "")
    RUBY
  end

  def test_invalid_free_at_parse_depth_limit_over
    assert_separately([], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      begin
        require '-test-/regexp'
      rescue LoadError
      else
        bug = '[ruby-core:79624] [Bug #13234]'
        Bug::Regexp.parse_depth_limit = 10
        src = "[" * 100
        3.times do
          assert_raise_with_message(RegexpError, /parse depth limit over|unterminated character class/, bug) do
            Regexp.new(src)
          end
        end
      end
    end;
  end

  def test_match_cache_with_range_repeat
    pre = ->(n) {"a" * n + "!"}
    [
      /(?:a|a){4,}[bc]?\z/,
      /(?:a+){4,}[bc]?\z/,
      /(?:a|a){2,100}[bc]?\z/,
      /(?:a|a){4,}?[bc]?\z/,
    ].each do |re|
      assert_linear_performance([10, 29], pre: pre) do |s|
        assert_no_match(re, s)
      end
    end
  end

  def test_match_cache_with_range_repeat_in_lookaround
    re = /(?!(?:[^#]+?){3,}\0c?.)/n
    assert_equal(0, "ab\0c!" =~ re)
    assert_equal(6, "\0" * 10 =~ re)
    assert_equal(36, "\0" * 40 =~ re)
  end

  def test_absent
    assert_equal(0, /(?~(a|c)c)/ =~ "abb")
    assert_equal("abb", $&)

    assert_equal(0, /\/\*((?~\*\/))\*\// =~ "/*abc*def/xyz*/ /* */")
    assert_equal("abc*def/xyz", $1)

    assert_equal(0, /(?~(a)c)/ =~ "abb")
    assert_nil($1)

    assert_equal(0, /(?~(a))/ =~ "")
    assert_nil($1)
  end

  def test_backref_ignorecase_at_end_of_string
    assert_no_match(/(k\0)\1/i, "k\0\u212a")
    assert_match(/(k)\1/i, "k\u212a")
    assert_match(/(k\0)\1/i, "k\0\u212a\0")
  end

  def test_backref_ignorecase_fold_length
    assert_equal(0, /(\u212a)\1/i =~ "\u212ak")
    assert_equal(0, /(?:(?<a>\u212a)|(?<a>x))\k<a>/i =~ "\u212ak")
    assert_equal(0, /(?<a>\u212a)\k<a+0>/i =~ "\u212ak")
    assert_nil(/(\u212a)\1/i =~ "\u212a")
  end

  def test_backref_ignorecase_fold_length_estimate
    assert_equal(0, /(k)\1\z/i =~ "k\u212a")
    assert_equal(0, /(\u212a)\1\z/i =~ "\u212ak")
    assert_equal(0, /(k)\1abc/i =~ "k\u212aabc")
    assert_equal(0, /abc(k)\1\z/i =~ "abck\u212a")
    assert_equal(0, /(k)\1\Z/i =~ "k\u212a\n")
    assert_equal(0, /(?<a>\u212a)\k<a>\z/i =~ "\u212ak")
    assert_equal(1, /(?<a>\u212a)\k<a+0>\z/i =~ "x\u212ak")
    assert_equal(0, /(s)\1\z/i =~ "s\u017f")
    assert_nil(/(k)\1\z/i =~ "k\u212ax")
  end

  def test_ignorecase_fold_length_estimate
    assert_equal(0, /k\z/i =~ "\u212a")
    assert_equal(1, /k\z/i =~ "a\u212a")
    assert_equal(0, /(?:k|s)\z/i =~ "\u212a")
    assert_equal(0, /(?:k|s)x/i =~ "\u212ax")
    assert_equal(0, /s\z/i =~ "\u017f")
    assert_nil(/k\z/i =~ "\u212ax")
    assert_equal(0, /\u2c65\z/i =~ "\u023a")
    assert_equal(0, /\A\u2c65/i =~ "\u023a")
    assert_equal(0, /x\u2c65/i =~ "x\u023a")
    assert_equal(0, /\u2c65\u2c65\u2c65\u2c65\z/i =~ "\u023a" * 4)
    assert_equal(0, /kkkk\z/i =~ "\u212a" * 4)
  end

  def test_match_cache_large_table
    # The match cache table has a bit for each point (about 200,000 here) at
    # each position; past 64 MB it is sparse.  It had no bound: a large pattern
    # and a long subject could ask for terabytes.
    re = /(?:a|a){0,100000}(?:a|a)*[bc]?\z/
    EnvUtil.suppress_warning {assert_send([Regexp, :linear_time?, re])}
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      Regexp.timeout = 30
      re = /(?:a|a){0,100000}(?:a|a)*[bc]?\z/
      assert_equal(3001, re =~ "a" * 3000 + "!")
    end;
  end

  def test_backref_overrun
    assert_raise_with_message(SyntaxError, /invalid backref number|capture number is too large/) do
      eval(%["".match(/(())(?<X>)((?(90000)))/)])
    end
  end

  def test_bug18631
    assert_kind_of MatchData, /(?<x>a)(?<x>aa)\k<x>/.match("aaaaa")
    assert_kind_of MatchData, /(?<x>a)(?<x>aa)\k<x>/.match("aaaa")
    assert_kind_of MatchData, /(?<x>a)(?<x>aa)\k<x>/.match("aaaab")
  end

  def test_invalid_group
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    begin;
      assert_raise_with_message(RegexpError, /invalid conditional pattern|too many branches in conditional group/) do
        Regexp.new("((?(1)x|x|)x)+")
      end
    end;
  end

  def test_invalid_condition_in_alternation_and_call
    assert_raise_with_message(RegexpError, /invalid conditional pattern|too many branches in conditional group/) do
      Regexp.new("(x)|(?(1)x|x|)")
    end
    assert_raise_with_message(RegexpError, /invalid conditional pattern|too many branches in conditional group/) do
      Regexp.new("(?<b>x)(?<a>(?(<b>)x|x|))\\g<a>")
    end
  end

  def test_too_big_number_for_repeat_range
    assert_raise_with_message(SyntaxError, /too big number for repeat range|number in quantifier is too large/) do
      eval(%[/|{1000000}/])
    end
  end

  # This assertion is for porting x2() tests in testpy.py of Onigmo.
  def assert_match_at(re, str, positions, msg = nil)
    re = Regexp.new(re) unless re.is_a?(Regexp)

    match = re.match(str)

    assert_not_nil match, message(msg) {
      "Expected #{re.inspect} to match #{str.inspect}"
    }

    if match
      actual_positions = (0...match.size).map { |i|
        [match.begin(i), match.end(i)]
      }

      assert_equal positions, actual_positions, message(msg) {
        "Expected #{re.inspect} to match #{str.inspect} at: #{positions.inspect}"
      }
    end
  end

  def assert_match_each(re, conds, msg = nil)
    errs = conds.select {|str, match| match ^ (re =~ str)}
    msg = message(msg) {
      "Expected #{re.inspect} to\n" +
      errs.map {|str, match| "\t#{'not ' unless match}match #{str.inspect}"}.join(",\n")
    }
    assert_empty(errs, msg)
  end

  def test_s_timeout
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(0.2).inspect }
    begin;
      Regexp.timeout = timeout
      assert_in_delta(timeout, Regexp.timeout, timeout * 2 * Float::EPSILON)

      t = Time.now
      assert_raise_with_message(Regexp::TimeoutError, "regexp match timeout") do
        # A typical ReDoS case
        /^(a*)*\1$/ =~ "a" * 1000000 + "x"
      end
      t = Time.now - t

      assert_operator(timeout, :<=, [timeout * 1.5, 1].max)
    end;
  end

  def test_s_timeout_corner_cases
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    begin;
      assert_nil(Regexp.timeout)

      # This is just an implementation detail that users should not depend on:
      # If Regexp.timeout is set to a value greater than the value that can be
      # represented in the internal representation of timeout, it uses the
      # maximum value that can be represented.
      Regexp.timeout = Float::INFINITY
      assert_equal(((1<<64)-1) / 1000000000.0, Regexp.timeout)

      Regexp.timeout = 1e300
      assert_equal(((1<<64)-1) / 1000000000.0, Regexp.timeout)

      assert_raise(ArgumentError) { Regexp.timeout = Float::NAN }
      assert_raise(ArgumentError) { Regexp.timeout = 0 }
      assert_raise(ArgumentError) { Regexp.timeout = -1 }

      Regexp.timeout = nil
      assert_nil(Regexp.timeout)
    end;
  end

  def test_s_timeout_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", "[Bug #20228]", rss: true, samples: 100..200)
      Regexp.timeout = 0.000001
      regex = Regexp.new("^#{"(a*)" * 10_000}x$")
      str = "a" * 1_000_000 + "x"

      code = proc do
        regex =~ str
      rescue
      end

      10.times(&code)
    begin;
      100.times(&code)
    end;
  end

  def test_match_interrupted_no_memory_leak
    # An exception from the interrupts (Thread#raise, which Timeout.timeout
    # uses) jumped out of the matcher and leaked the match stack.
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", rss: true, samples: 2..6)
      Thread.report_on_exception = false
      regex = /(a|a)*(a*)*\\1(?!a)(?<!a)/ # a back reference: no match cache
      str = "a" * 20_000

      code = proc do
        q = Thread::Queue.new
        th = Thread.new { q << 1; regex.match?(str) }
        q.pop # the thread keeps the GVL into the match
        th.raise(IOError)
        begin
          th.join
        rescue IOError
        else
          raise "the match was not interrupted"
        end
      end

      2.times(&code)
    begin;
      5.times(&code)
    end;
  end

  def test_warning_raise_no_memory_leak
    # An exception from Warning.warn jumped out of the parser and leaked the
    # parse tree built so far.
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", rss: true, samples: 2..10)
      $VERBOSE = true
      def Warning.warn(*) = raise("warned")
      src = "(?:abc|def)" * 1_000 + "[aa]"

      code = proc do
        Regexp.new(src)
      rescue RuntimeError
      end

      10.times(&code)
    begin;
      100.times(&code)
    end;
  end

  def test_warning_raise
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      $VERBOSE = true
      def Warning.warn(msg, **) = raise(ArgumentError, msg)
      e = assert_raise(ArgumentError) { Regexp.new("[aa]") }
      assert_match(/character class has duplicated range: \/\[aa\]\//, e.message)
      if Ruby::REGEXP_ENGINE == "naraku"
        e = assert_raise(RegexpError) { Regexp.new("[aa](") }
        assert_match(/unterminated group/, e.message)
      else
        # the warning still comes before the error
        e = assert_raise(ArgumentError) { Regexp.new("[aa](") }
        assert_match(/character class has duplicated range/, e.message)
      end
      e = assert_raise(ArgumentError) { eval("/[bb]/", nil, "lit.rb", 3) }
      assert_match(/\Alit\.rb:3: warning: character class has duplicated range/, e.message)
    end;
  end

  def test_bug_20453
    re = Regexp.new("^(a*)x$", timeout: 0.001)

    assert_raise(Regexp::TimeoutError) do
      re =~ "a" * 10000000 + "x"
    end
  end

  def test_bug_20886
    re = Regexp.new("d()*+|(a*)a*\\2bc", timeout: 0.02)
    assert_raise(Regexp::TimeoutError) do
      re === "b" + "a" * 1000 + "!bc"
    end
  end

  def per_instance_redos_test(global_timeout, per_instance_timeout, expected_timeout)
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}", timeout: 60)
      global_timeout = #{ EnvUtil.apply_timeout_scale(global_timeout).inspect }
      per_instance_timeout = #{ (per_instance_timeout ? EnvUtil.apply_timeout_scale(per_instance_timeout) : nil).inspect }
      expected_timeout = #{ EnvUtil.apply_timeout_scale(expected_timeout).inspect }
    begin;
      Regexp.timeout = global_timeout

      re = Regexp.new("^(a*)\\1b?a*$", timeout: per_instance_timeout)
      if per_instance_timeout
        assert_in_delta(per_instance_timeout, re.timeout, per_instance_timeout * 2 * Float::EPSILON)
      else
        assert_nil(re.timeout)
      end

      t = Time.now
      assert_raise_with_message(Regexp::TimeoutError, "regexp match timeout") do
        re =~ "a" * 1000000 + "x"
      end
      t = Time.now - t

      assert_in_delta(expected_timeout, t, expected_timeout * 3 / 4)
    end;
  end

  def test_timeout_shorter_than_global
    omit "timeout test is too unstable on s390x" if RUBY_PLATFORM =~ /s390x/
    per_instance_redos_test(10, 0.5, 0.5)
  end

  def test_timeout_longer_than_global
    per_instance_redos_test(0.01, 0.5, 0.5)
  end

  def test_timeout_nil
    per_instance_redos_test(0.5, nil, 0.5)
  end

  def test_timeout_corner_cases
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    begin;
      assert_nil(//.timeout)

      # This is just an implementation detail that users should not depend on:
      # If Regexp.timeout is set to a value greater than the value that can be
      # represented in the internal representation of timeout, it uses the
      # maximum value that can be represented.
      assert_equal(((1<<64)-1) / 1000000000.0, Regexp.new("foo", timeout: Float::INFINITY).timeout)

      assert_equal(((1<<64)-1) / 1000000000.0, Regexp.new("foo", timeout: 1e300).timeout)

      assert_raise(ArgumentError) { Regexp.new("foo", timeout: Float::NAN) }
      assert_raise(ArgumentError) { Regexp.new("foo", timeout: 0) }
      assert_raise(ArgumentError) { Regexp.new("foo", timeout: -1) }
    end;
  end

  def test_timeout_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", "[Bug #20650]", rss: true, samples: 100..200)
      regex = Regexp.new("^#{"(a*)" * 10_000}x$", timeout: 0.000001)
      str = "a" * 1_000_000 + "x"

      code = proc do
        regex =~ str
      rescue
      end

      10.times(&code)
    begin;
      100.times(&code)
    end;
  end

  def test_resource_options
    re = Regexp.new("a", pattern_limits: {max_interval_bound: 100, unknown_key: 1},
                    match_limits: {max_memo_table_size: 1 << 20, unknown_key: 1},
                    match_options: {memo_table: :auto, unknown_key: 1},
                    no_backtrack: false, must_be_memoizable: false)
    assert_equal(/a/, re)
    assert_nil(re.timeout)
    assert_nil(Regexp.new("a", match_limits: {timeout: 1.5}).timeout)
    assert_equal(1.0, Regexp.new("a", timeout: 1, match_limits: {timeout: 1.5}).timeout)
    assert_raise(TypeError) { Regexp.new("a", pattern_limits: 1) }
    assert_raise(TypeError) { Regexp.new("a", match_limits: 1) }
    assert_raise(TypeError) { Regexp.new("a", match_options: 1) }
    assert_raise(ArgumentError) { Regexp.new("a", no_backtrack: 1) }
    assert_raise(ArgumentError) { Regexp.new("a", must_be_memoizable: 1) }
  end

  def test_resource_option_readers
    re = Regexp.new("a", timeout: 1.5)
    assert_not_include(re.match_limits.keys, :timeout)
    assert_kind_of(Hash, re.pattern_limits)
    assert_kind_of(Hash, re.match_options)
    assert_equal(false, re.no_backtrack)
    assert_equal(false, re.must_be_memoizable)
    %i[pattern_limits= match_limits= match_options= no_backtrack= must_be_memoizable=].each do |name|
      assert_not_respond_to(re, name)
    end
  end

  def test_resource_options_on_naraku
    omit "Onigmo ignores the resource options but the timeout" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_raise(RegexpError) { Regexp.new("(a)\\1", no_backtrack: true) }
    assert_equal(/a+/, Regexp.new("a+", no_backtrack: true))
    assert_raise(RegexpError) { Regexp.new("(a)\\1", must_be_memoizable: true) }
    assert_raise(RegexpError) { Regexp.new(/(a)\1/, must_be_memoizable: true) }
    assert_equal(/(a|a)*b/, Regexp.new("(a|a)*b", must_be_memoizable: true))
    assert_raise(RegexpError) { Regexp.new("a{10}", pattern_limits: {max_interval_bound: 5}) }
    assert_equal(/a{5}/, Regexp.new("a{5}", pattern_limits: {max_interval_bound: 5}))
    assert_raise(ArgumentError) { Regexp.new("a", pattern_limits: {max_interval_bound: -1}) }
    assert_raise(RangeError) { Regexp.new("a", pattern_limits: {max_interval_bound: 1 << 40}) }
    assert_raise(ArgumentError) { Regexp.new("a", match_options: {memo_table: :unknown}) }
    %i[upgrade_len upgrade_ticks].each do |key|
      [-1, 1.0, "1", :a, 1 << 64].each do |value|
        assert_raise_with_message(ArgumentError, "invalid #{key}: #{value.inspect}", key) do
          Regexp.new("a", match_options: {key => value})
        end
      end
      [0, 1, 1 << 20].each do |value|
        re = Regexp.new("(a|b)*c", match_options: {key => value})
        assert_equal(value, re.match_options[key], key)
        assert_equal(0, re =~ "abac", key)
        assert_equal(%w[abac abc], ["abac", "x" * 5000 + "abc"].map { re.match(it)[0] }, key)
      end
    end

    re = Regexp.new("(?:a|aa)*\\z(?<=b)", match_limits: {max_memo_table_size: 16}, match_options: {memo_table: :keep_all})
    str = "a" * 2000
    assert_raise_with_message(Regexp::MemoryLimitError, /memo table/) { re =~ str }
    assert_raise(Regexp::MemoryLimitError) { re.dup =~ str }
    assert_raise(Regexp::MemoryLimitError) { re =~ "\u3042" + str }
    assert_nil(Regexp.new(re) =~ str)
    re = Regexp.new("(?:a|aa)*\\z(?<=b)", match_limits: {max_match_stack_size: 64})
    assert_raise_with_message(Regexp::MemoryLimitError, /stack/) { re =~ str }
  end

  def test_memory_limit_error
    assert_operator(Regexp::MemoryLimitError, :<, RegexpError)
  end

  def test_program_errors_on_naraku
    omit "Onigmo compiles the program when it makes a regexp" unless Ruby::REGEXP_ENGINE == "naraku"
    %w[parse.y prism].each do |parser|
      assert_separately(["--parser=#{parser}"], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        re = eval('/(**no_backtrack)(a)\1/')
        assert_equal(["(**no_backtrack)(a)\\1", []], [re.source, re.names])
        assert_raise(RegexpError) { re =~ "aa" }
        assert_raise(RegexpError) { "aa".scan(re) }
        assert_raise(RegexpError) { re.dup =~ "aa" }
        assert_raise(RegexpError) { Regexp.new(re, pattern_limits: {max_dfa_cache_size: 1 << 20}) }
        assert_raise(RegexpError) { Regexp.new('(**no_backtrack)(a)\1') }
        restored = Marshal.load(Marshal.dump(re))
        assert_equal(re, restored)
        assert_raise(RegexpError) { restored =~ "aa" }
        Warning[:experimental] = false
        sub = Class.new(Regexp).new(re)
        assert_equal([sub.class, RegexpError], Ractor.new(sub) { |r| [r.class, (r =~ "aa" rescue $!.class)] }.value)
        iseq = RubyVM::InstructionSequence.compile('/(**no_backtrack)(a)\1/')
        restored = RubyVM::InstructionSequence.load_from_binary(iseq.to_binary).eval
        assert_raise(RegexpError) { restored =~ "aa" }

        re = eval('/(*class_sets)(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)[^[:alpha:]]/i'.encode("UTF-8"))
        str = "abcdefghijk1".encode("UTF-8")
        assert_raise(RegexpError) { re =~ str }
        assert_equal(0, re =~ str.encode("EUC-JP"))
        assert_equal(%w[a b c d e f g h i j k], $~.captures)
        assert_equal([%w[a b c d e f g h i j k]], str.encode("EUC-JP").scan(re))
        assert_raise(RegexpError) { re =~ str }
        assert_raise(RegexpError) { Regexp.new('(*class_sets)[^[:alpha:]]'.encode("UTF-8"), Regexp::IGNORECASE) }
        assert_equal(0, Regexp.new('(*class_sets)[^[:alpha:]]'.encode("EUC-JP"), Regexp::IGNORECASE) =~ "1")
        assert_raise(RegexpError) { eval('/x#{re}/'.encode("UTF-8")) }
        assert_raise(RegexpError) { Regexp.union(re, "\u00e9") }
      end;
    end
  end

  def test_ractor_copy_keeps_settings
    omit "Onigmo ignores the magic comment regexp_feature_set" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      Warning[:experimental] = false
      def settings(re)
        [re.timeout, re.pattern_limits, re.match_limits, re.match_options, re.no_backtrack, re.must_be_memoizable]
      end
      names = "# regexp_feature_set: character_names\n".encode("UTF-8")
      klass = Class.new(Regexp)
      re = eval(names + 'klass.new(%q[\N{LATIN SMALL LETTER A}], timeout: 1, pattern_limits: {max_interval_bound: 50}, ' \
                        'match_limits: {max_memo_table_size: 1 << 20}, match_options: {memo_table: :keep_all}, ' \
                        'no_backtrack: true, must_be_memoizable: true)')
      kept = settings(re)
      settings(Regexp.new("a")).zip(kept) { |default, setting| assert_not_equal(default, setting) }
      assert_equal(0, re =~ "a")
      copied, matched, copied_settings = Ractor.new(re) { |r| [r, r =~ "a", settings(r)] }.value
      assert_equal([klass, 0, kept], [copied.class, matched, copied_settings])
      assert_equal([re, 0, kept], [copied, copied =~ "a", settings(copied)])
    end;
  end

  def test_warning_of_negated_class_with_strings
    omit "Onigmo has no strings in a class" unless Ruby::REGEXP_ENGINE == "naraku"
    warning = %r[strings in negated character class ignored: /\(\*string_escapes\)\[\^\\q\{ab\|c\}\]/]
    re = assert_warning(warning) { Regexp.new('(*string_escapes)[^\q{ab|c}]') }
    assert_equal([nil, 0, 0], [re =~ "c", re =~ "ab", re =~ "d"])
    assert_warning(warning) { eval('/(*string_escapes)[^\q{ab|c}]/') }
    assert_raise(RegexpError) { Regexp.new('(*string_escapes)(*class_sets)[^\q{ab|c}]') }
  end

  def test_resource_option_readers_on_naraku
    omit "Onigmo ignores the resource options but the timeout" unless Ruby::REGEXP_ENGINE == "naraku"
    re = Regexp.new("a", pattern_limits: {max_interval_bound: 5}, match_limits: {max_memo_table_size: 16},
                    match_options: {memo_table: :keep_all}, no_backtrack: true, must_be_memoizable: true)
    assert_equal(5, re.pattern_limits[:max_interval_bound])
    assert_equal(16, re.match_limits[:max_memo_table_size])
    assert_equal(:keep_all, re.match_options[:memo_table])
    assert_equal(true, re.no_backtrack)
    assert_equal(true, re.must_be_memoizable)
    assert_equal(re.match_limits, re.dup.match_limits)
    assert_equal(%i[max_interval_bound max_parse_depth max_parse_arena_size max_parse_stack_size max_nfa_size
                    max_dfa_cache_size max_pike_cache_size], /a/.pattern_limits.keys)
    assert_equal(%i[max_match_stack_size max_memo_table_size], /a/.match_limits.keys)
    assert_equal({memo_table: :auto, upgrade_len: 4096, upgrade_ticks: 10000}, /a/.match_options)

    str = "a" * 2000
    re = Regexp.new("(**max_memo_table_size=16)(?:a|aa)*\\z(?<=b)",
                    match_limits: {max_memo_table_size: 1 << 30}, match_options: {memo_table: :keep_all})
    assert_raise(Regexp::MemoryLimitError) { re =~ str }
    assert_equal(1 << 30, re.match_limits[:max_memo_table_size])
  end

  def test_upgrade_releases_fast_compile_on_naraku
    omit "Onigmo has no fast compile" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_separately(%w[-robjspace -rstrscan], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      Warning[:deprecated] = false
      upgrades = [
        proc { it.match?("x" * 5000) },
        proc { StringScanner.new("x" * 5000).scan_until(it) },
        proc { Regexp.linear_time?(it) },
      ]
      kept = %w[(a|b)*c [a-z]+x].flat_map do |src|
        upgrades.map do |upgrade|
          full = Regexp.new(src, match_options: {upgrade_len: 0}).tap(&upgrade)
          ObjectSpace.memsize_of(Regexp.new(src).tap(&upgrade)) - ObjectSpace.memsize_of(full)
        end
      end
      assert_equal([kept[0]] * 6, kept)
    end;
  end

  def test_match_in_ractors_at_once
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      re = /(a|b)*c/
      strs = (1..40).map { |i| ["ab" * (i * 100) + "c", "ab" * (i * 100)] }
      ractors = 4.times.map do
        Ractor.new(re, strs) { |re, strs| strs.map { |hit, miss| [re.match?(hit), re =~ miss, hit.scan(re).size] } }
      end
      assert_equal([[[true, nil, 1]] * strs.size] * 4, ractors.map(&:value))
    end;
  end

  def test_memsize_of_regexp_while_ractors_match
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60, require: "objspace")
    begin;
      re = /(a|b)*c/
      str = "ab" * 100 + "c"
      ractors = 4.times.map do
        Ractor.new(re, str) do |re, str|
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 1
          count = 0
          count += 1 while re.match?(str) && Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
          count
        end
      end
      deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 0.5
      sizes = []
      sizes << ObjectSpace.memsize_of(re) while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
      assert_operator(sizes.min, :>, 0)
      assert_operator(ractors.map(&:value).min, :>, 0)
    end;
  end

  def test_stateless_program_in_ractors_on_naraku
    omit "Onigmo runs a program in Ractors at once" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60, require: "objspace")
    begin;
      re = /(a|b)*c/
      long = "ab" * 1_000_000 + "c"
      ractors = 4.times.map do
        Ractor.new(re, long) do |re, long|
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 0.3
          matched = true
          matched &&= re.match?(long) while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
          matched
        end
      end
      assert_equal([true] * 4, ractors.map(&:value))
      lent = ObjectSpace.memsize_of(re)

      ractors = 4.times.map do
        Ractor.new(re) do |re|
          10_000.times.map { [re.match?("ababc"), re =~ "abab", "abcabc".scan(re)] }.uniq
        end
      end
      assert_equal([[[true, nil, [["b"], ["b"]]]]] * 4, ractors.map(&:value))
      assert_equal(0, re =~ "ababc")
      assert_operator(ObjectSpace.memsize_of(re), :<, lent)
    end;
  end

  def test_program_over_cache_limits_in_ractors_on_naraku
    omit "Onigmo has no limits of the caches" unless Ruby::REGEXP_ENGINE == "naraku"
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      re = Regexp.new('(?:a|b)*a(?:a|b){20}', pattern_limits: {max_dfa_cache_size: 65536})
      hit = "a" + "b" * 20
      miss = "b" * 30
      ractors = 4.times.map do
        Ractor.new(re, hit, miss) do |re, hit, miss|
          5_000.times.map { [re.match?(hit), re =~ miss, (hit + miss).scan(re).size] }.uniq
        end
      end
      assert_equal([[[true, nil, 1]]] * 4, ractors.map(&:value))
    end;
  end

  def test_match_in_ractors_while_programs_are_freed
    assert_ractor("#{<<~"begin;"}\n#{<<~'end;'}", timeout: 60)
    begin;
      re = /(a|b)*c/
      long = "ab" * 1_000_000 + "c"
      ractors = 2.times.map do
        Ractor.new(re, long) do |re, long|
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 0.5
          results = []
          results << re.match?(long) << (re =~ long) while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
          results.uniq
        end
      end
      ractors += 2.times.map do
        Ractor.new(re) do |re|
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 0.5
          results = []
          results << [re.match?("ababc"), re =~ "abab", "abcabc".scan(re).size] while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
          results.uniq
        end
      end
      assert_equal([[true, 0]] * 2 + [[[true, nil, 2]]] * 2, ractors.map(&:value))
    end;
  end

  def test_timeout_at_head_of_pattern
    omit "Onigmo has no settings at the head of a pattern" unless Ruby::REGEXP_ENGINE == "naraku"
    re = Regexp.new("(*timeout=0.01)(?:(a)|aa)*\\1\\z(?<=b)")
    assert_nil(re.timeout)
    assert_raise(Regexp::TimeoutError) { re =~ "a" * 2000 }
    re = Regexp.new("(*timeout=0.01)(?:(a)|aa)*\\1\\z(?<=b)", timeout: 0.2)
    t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    assert_raise(Regexp::TimeoutError) { re =~ "a" * 2000 }
    assert_operator(Process.clock_gettime(Process::CLOCK_MONOTONIC) - t, :>=, 0.2)
  end

  def test_match_cache_exponential
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/^(a*)*$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_square
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/^a*b?a*$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_atomic
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/^a*?(?>a*a*)$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_atomic_complex
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/a*(?>a*)ab/ =~ "a" * 1000000 + "b")
    end;
  end

  def test_match_cache_possessive_in_atomic
    assert_send [Regexp, :linear_time?, /(?>a*b)c/]
    assert_send [Regexp, :linear_time?, /(?=a*b)/]
    assert_send [Regexp, :linear_time?, /(?!a*b)/]
    pre = ->(n) {"1" + "a" * n}
    assert_linear_performance([10, 3000], pre: pre) do |s|
      assert_match(/\A(?>a*b|.)*(?>a*b|.)*\d/, s)
    end
  end

  def test_match_cache_positive_look_ahead
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}", timeout: 30)
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
       Regexp.timeout = timeout
       assert_nil(/^a*?(?=a*a*)$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_positive_look_ahead_complex
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}", timeout: 30)
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
       Regexp.timeout = timeout
       assert_equal(/(?:(?=a*)a)*/ =~ "a" * 1000000, 0)
    end;
  end

  def test_match_cache_negative_look_ahead
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/^a*?(?!a*a*)$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_positive_look_behind
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/(?<=abc|def)(a|a)*$/ =~ "abc" + "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_negative_look_behind
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/(?<!x)(a|a)*$/ =~ "a" * 1000000 + "x")
    end;
  end

  def test_match_cache_with_peek_optimization
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout
      assert_nil(/a+z/ =~ "a" * 1000000 + "xz")
    end;
  end

  def test_match_cache_with_zero_upper
    pre = ->(n) {"a" * n + "x"}
    [
      /\A(?:a{0,0}?|a)*\z/,
      /\A(?:(?:a|a)*){0,0}?\z/,
    ].each do |re|
      assert_linear_performance([10, 29], pre: pre) do |s|
        assert_nil(re =~ s)
      end
    end
  end

  def test_cache_opcodes_initialize
    str = 'test1-test2-test3-test4-test_5'
    re = '^([0-9a-zA-Z\-/]*){1,256}$'
    100.times do
      assert !Regexp.new(re).match?(str)
    end
  end

  def test_bug_19273 # [Bug #19273]
    pattern = /(?:(?:-?b)|(?:-?(?:1_?(?:0_?)*)?0))(?::(?:(?:-?b)|(?:-?(?:1_?(?:0_?)*)?0))){0,3}/
    assert_equal("10:0:0".match(pattern)[0], "10:0:0")
  end

  def test_bug_19467 # [Bug #19467]
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
      timeout = #{ EnvUtil.apply_timeout_scale(10).inspect }
    begin;
      Regexp.timeout = timeout

      assert_nil(/\A.*a.*z\z/ =~ "a" * 1000000 + "y")
    end;
  end

  def test_bug_19476 # [Bug #19476]
    assert_equal("123456789".match(/(?:x?\dx?){2,10}/)[0], "123456789")
    assert_equal("123456789".match(/(?:x?\dx?){2,}/)[0], "123456789")
  end

  def test_encoding_flags_are_preserved_when_initialized_with_another_regexp
    re = Regexp.new("\u2018hello\u2019".encode("UTF-8"))
    str = "".encode("US-ASCII")

    assert_nothing_raised do
      str.match?(re)
      str.match?(Regexp.new(re))
    end
  end

  def test_bug_19537 # [Bug #19537]
    str = 'aac'
    re = '^([ab]{1,3})(a?)*$'
    100.times do
      assert !Regexp.new(re).match?(str)
    end
  end

  def test_bug_20083 # [Bug #20083]
    re = /([\s]*ABC)$/i
    (1..100).each do |n|
      text = "#{"0" * n}ABC"
      assert text.match?(re)
    end
  end

  def test_bug_20098 # [Bug #20098]
    assert(/a((.|.)|bc){,4}z/.match? 'abcbcbcbcz')
    assert(/a(b+?c*){4,5}z/.match? 'abbbccbbbccbcbcz')
    assert(/a(b+?(.|.)){2,3}z/.match? 'abbbcbbbcbbbcz')
    assert(/a(b*?(.|.)[bc]){2,5}z/.match? 'abcbbbcbcccbcz')
    assert(/^(?:.+){2,4}?b|b/.match? "aaaabaa")
  end

  def test_bug_20207 # [Bug #20207]
    assert(!'clan'.match?(/(?=.*a)(?!.*n)/))
  end

  def test_bug_20212 # [Bug #20212]
    regex = Regexp.new(
      /\A((?=.*?[a-z])(?!.*--)[a-z\d]+[a-z\d-]*[a-z\d]+).((?=.*?[a-z])(?!.*--)[a-z\d]+[a-z\d-]*[a-z\d]+).((?=.*?[a-z])(?!.*--)[a-z]+[a-z-]*[a-z]+).((?=.*?[a-z])(?!.*--)[a-z]+[a-z-]*[a-z]+)\Z/x
    )
    string = "www.google.com"
    100.times.each { assert(regex.match?(string)) }
  end

  def test_bug_20246 # [Bug #20246]
    assert_equal '1.2.3', '1.2.3'[/(\d+)(\.\g<1>){2}/]
    assert_equal '1.2.3', '1.2.3'[/((?:\d|foo|bar)+)(\.\g<1>){2}/]
  end

  def test_search_bol_in_group_after_bounded_prefix
    assert_equal(16, /\s{0,5}(^end)/ =~ "def foo; bar end\nend\n")
    assert_equal(11, /(?:\r?\n){0,2}(^--)/ =~ "aaaaaaaa --\n--\n")
    assert_equal(24, / {0,4}(^abc)/ =~ ("x" * 20) + "abc\nabc\n")
    assert_equal(24, /\b.{0,3}(^abc)/ =~ ("x" * 20) + "abc\nabc\n")
  end

  def test_linear_time_p_deprecated
    assert_deprecated_warning(/Regexp\.linear_time\? is deprecated$/) {Regexp.linear_time?(/a/)}
  end

  def test_linear_time_p
    EnvUtil.suppress_warning do
      assert_send [Regexp, :linear_time?, /a/]
      assert_send [Regexp, :linear_time?, 'a']
      assert_send [Regexp, :linear_time?, 'a', Regexp::IGNORECASE]
      assert_not_send [Regexp, :linear_time?, /(a)\1/]
      assert_not_send [Regexp, :linear_time?, "(a)\\1"]

      if Ruby::REGEXP_ENGINE == "naraku"
        assert_send [Regexp, :linear_time?, /(?=(a))/]
        assert_send [Regexp, :linear_time?, /(?!(a))/]
      else
        assert_not_send [Regexp, :linear_time?, /(?=(a))/]
        assert_not_send [Regexp, :linear_time?, /(?!(a))/]
      end

      assert_send [Regexp, :linear_time?, /(?:b{0,0}?a){2,3}/]

      assert_send [Regexp, :linear_time?, /(a\1){0}/]

      assert_raise(TypeError) {Regexp.linear_time?(nil)}
      assert_raise(TypeError) {Regexp.linear_time?(Regexp.allocate)}
    end
  end

  def test_linear_performance
    pre = ->(n) {[Regexp.new("a?" * n + "a" * n), "a" * n]}
    assert_linear_performance([10, 29], pre: pre) do |re, s|
      re =~ s
    end
  end

  def test_bug_16145_and_bug_21176_caseinsensitive_small # [Bug#16145] [Bug#21176]
    encodings = [Encoding::UTF_8, Encoding::ISO_8859_1]
    encodings.each do |enc|
      o_acute_lower = "\u00F3".encode(enc)
      o_acute_upper = "\u00D3".encode(enc)
      assert_match(/[x#{o_acute_lower}]/i, "abc#{o_acute_upper}", "should match o acute case insensitive")

      e_acute_lower = "\u00E9".encode(enc)
      e_acute_upper = "\u00C9".encode(enc)
      assert_match(/[x#{e_acute_lower}]/i, "CAF#{e_acute_upper}", "should match e acute case insensitive")
    end
  end

  def test_too_many_range_repeat
    omit "The limit on the range repeats is Onigmo's" if Ruby::REGEXP_ENGINE == "naraku"
    source = '(?:foobar){0,100}' * 100000
    assert_raise(RegexpError) { Regexp.new(source) }
    assert_raise(SyntaxError) { eval("/#{source}/") }
  end

  def test_too_many_null_check
    omit "The limit on the empty loop checks is Onigmo's" if Ruby::REGEXP_ENGINE == "naraku"
    source = '(?:(?:foo)?|(?:bar)?)*' * 100000
    assert_raise(RegexpError) { Regexp.new(source) }
    assert_raise(SyntaxError) { eval("/#{source}/") }
  end

  def test_nested_repeat_expansion_overflow
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}", timeout: 30)
    begin;
      # A nested repeat whose expanded size overflows int must not be
      # unrolled: the compiler used to hang or emit wrapped jump offsets.
      ["(?:.{90000,}){90000}", "(?:.{46341,}){46341}"].each do |src|
        re = Regexp.new(src)
        assert_nil(re.match("x" * 10), src)
      end
    end;
  end

  def test_too_big_compiled_program_length
    omit "The limit on the compiled program length is Onigmo's" if Ruby::REGEXP_ENGINE == "naraku"
    k, rest = (2**32 - 217).divmod(100_001)
    assert_raise_with_message(RegexpError, /too big compiled program/) do
      Regexp.new("(?:#{'.{100000,}' * k}.{#{rest - 1},})?")
    end
  end

  def test_look_behind_length_overflow
    omit "The limit on the look-behind length is Onigmo's" if Ruby::REGEXP_ENGINE == "naraku"
    ["(?<=(?:a{65536}){65536})b", "(?<=(?:a{32768}){65536})b", "(?<!(?:a{65536}){65536})b"].each do |src|
      assert_raise(RegexpError, src) { Regexp.new(src) }
    end
    assert_match(Regexp.new("(?<=(?:a{100}){100})b"), "a" * 10000 + "b")
  end
end
