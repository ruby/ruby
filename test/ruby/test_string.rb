# frozen_string_literal: false
require 'test/unit'
require '-test-/string'

class TestString < Test::Unit::TestCase
  WIDE_ENCODINGS = [
     Encoding::UTF_16BE, Encoding::UTF_16LE,
     Encoding::UTF_32BE, Encoding::UTF_32LE,
  ]

  def initialize(*args)
    @cls = String
    super
  end

  def S(*args, **kw)
    @cls.new(*args, **kw)
  end

  def test_s_new
    assert_equal("", S())
    assert_equal(Encoding::ASCII_8BIT, S().encoding)

    assert_equal("", S(""))
    assert_equal(__ENCODING__, S("").encoding)

    src = "RUBY"
    assert_equal(src, S(src))
    assert_equal(__ENCODING__, S(src).encoding)

    src.force_encoding("euc-jp")
    assert_equal(src, S(src))
    assert_equal(Encoding::EUC_JP, S(src).encoding)


    assert_equal("", S(encoding: "euc-jp"))
    assert_equal(Encoding::EUC_JP, S(encoding: "euc-jp").encoding)

    assert_equal("", S("", encoding: "euc-jp"))
    assert_equal(Encoding::EUC_JP, S("", encoding: "euc-jp").encoding)

    src = "RUBY"
    assert_equal(src, S(src, encoding: "euc-jp"))
    assert_equal(Encoding::EUC_JP, S(src, encoding: "euc-jp").encoding)

    src.force_encoding("euc-jp")
    assert_equal(src, S(src, encoding: "utf-8"))
    assert_equal(Encoding::UTF_8, S(src, encoding: "utf-8").encoding)

    assert_equal("", S(capacity: 1000))
    assert_equal(Encoding::ASCII_8BIT, S(capacity: 1000).encoding)

    assert(S(capacity: -1000).inspect)

    assert_equal("", S(capacity: 1000, encoding: "euc-jp"))
    assert_equal(Encoding::EUC_JP, S(capacity: 1000, encoding: "euc-jp").encoding)

    assert_equal("", S("", capacity: 1000))
    assert_equal(__ENCODING__, S("", capacity: 1000).encoding)

    assert_equal("", S("", capacity: 1000, encoding: "euc-jp"))
    assert_equal(Encoding::EUC_JP, S("", capacity: 1000, encoding: "euc-jp").encoding)
  end

  def test_s_new_kw_splat
    assert_equal("", @cls.new(**nil))
    assert_equal("x", @cls.new("x", **nil))
    assert_equal(Encoding::EUC_JP, @cls.new("x", **{encoding: "euc-jp", capacity: 16}).encoding)
  end

  def test_initialize
    str = S("").freeze
    assert_equal("", str.__send__(:initialize))
    assert_raise(FrozenError){ str.__send__(:initialize, 'abc') }
    assert_raise(FrozenError){ str.__send__(:initialize, capacity: 1000) }
    assert_raise(FrozenError){ str.__send__(:initialize, 'abc', capacity: 1000) }
    assert_raise(FrozenError){ str.__send__(:initialize, encoding: 'euc-jp') }
    assert_raise(FrozenError){ str.__send__(:initialize, 'abc', encoding: 'euc-jp') }
    assert_raise(FrozenError){ str.__send__(:initialize, 'abc', capacity: 1000, encoding: 'euc-jp') }

    str = S("")
    assert_equal("mystring", str.__send__(:initialize, "mystring"))
    str = S("mystring")
    assert_equal("mystring", str.__send__(:initialize, str))
    str = S("")
    assert_equal("mystring", str.__send__(:initialize, "mystring", capacity: 1000))
    str = S("mystring")
    assert_equal("mystring", str.__send__(:initialize, str, capacity: 1000))

    if @cls == String
      100.times {
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa".
          __send__(:initialize, capacity: -1)
      }
    end
  end

  def test_initialize_shared
    S(str = "mystring" * 10).__send__(:initialize, capacity: str.bytesize)
    assert_equal("mystring", str[0, 8])
  end

  def test_initialize_nonstring
    assert_raise(TypeError) {
      S(1)
    }
    assert_raise(TypeError) {
      S(1, capacity: 1000)
    }
  end

  def test_new_capacity_without_super
    klass = Class.new(String) { def initialize(*) = nil }
    str = klass.new(capacity: 4096)
    assert_equal("", str)
    assert_predicate(str, :ascii_only?)
    assert_equal('""', str.inspect)
    assert_equal("", str.encode(Encoding::UTF_8))
  end

  def test_initialize_memory_leak
    return unless @cls == String

    assert_no_memory_leak([], '', <<-CODE, rss: true, samples: 2..100)
    1_000.times {('x'*100_000).__send__(:initialize, '')}
    CODE
  end

  # Bug #18154
  def test_initialize_nofree_memory_leak
    return unless @cls == String

    assert_no_memory_leak([], '', <<-CODE, rss: true, samples: 2..100)
    1_000.times {0.to_s.__send__(:initialize, capacity: 100_000)}
    CODE
  end

  def test_AREF # '[]'
    assert_equal("A",  S("AooBar")[0])
    assert_equal("B",  S("FooBaB")[-1])
    assert_equal(nil, S("FooBar")[6])
    assert_equal(nil, S("FooBar")[-7])

    assert_equal(S("Foo"), S("FooBar")[0,3])
    assert_equal(S("Bar"), S("FooBar")[-3,3])
    assert_equal(S(""),    S("FooBar")[6,2])
    assert_equal(nil,      S("FooBar")[-7,10])

    assert_equal(S("Foo"), S("FooBar")[0..2])
    assert_equal(S("Foo"), S("FooBar")[0...3])
    assert_equal(S("Bar"), S("FooBar")[-3..-1])
    assert_equal(S(""),    S("FooBar")[6..2])
    assert_equal(nil,      S("FooBar")[-10..-7])

    assert_equal(S("Foo"), S("FooBar")[/^F../])
    assert_equal(S("Bar"), S("FooBar")[/..r$/])
    assert_equal(nil,      S("FooBar")[/xyzzy/])
    assert_equal(nil,      S("FooBar")[/plugh/])

    assert_equal(S("Foo"), S("FooBar")[S("Foo")])
    assert_equal(S("Bar"), S("FooBar")[S("Bar")])
    assert_equal(nil,      S("FooBar")[S("xyzzy")])
    assert_equal(nil,      S("FooBar")[S("plugh")])

    assert_equal(S("Foo"), S("FooBar")[/([A-Z]..)([A-Z]..)/, 1])
    assert_equal(S("Bar"), S("FooBar")[/([A-Z]..)([A-Z]..)/, 2])
    assert_equal(nil,      S("FooBar")[/([A-Z]..)([A-Z]..)/, 3])
    assert_equal(S("Bar"), S("FooBar")[/([A-Z]..)([A-Z]..)/, -1])
    assert_equal(S("Foo"), S("FooBar")[/([A-Z]..)([A-Z]..)/, -2])
    assert_equal(nil,      S("FooBar")[/([A-Z]..)([A-Z]..)/, -3])

    o = Object.new
    def o.to_int; 2; end
    assert_equal("o", "foo"[o])

    assert_raise(ArgumentError) { "foo"[] }
  end

  def test_AREF_underflow
    require "rbconfig/sizeof"
    assert_equal(nil, S("\u{3042 3044 3046}")[RbConfig::LIMITS["LONG_MIN"], 1])
  end

  def test_range_with_len_max_end
    require "rbconfig/sizeof"
    max = 2 ** (RbConfig::SIZEOF['rb_len_t'] * 8 - 1) - 1

    assert_equal(S("ab"), S("ab")[0..max])
    assert_equal(S("b"), S("ab")[1..max])
    assert_equal(S("ab"), S("ab").byteslice(0..max))

    s = S("ab")
    assert_equal(S("ab"), s.slice!(0..max))
    assert_equal(S(""), s)

    s = S("ab")
    s[0..max] = S("x")
    assert_equal(S("x"), s)

    s = S("ab")
    s.bytesplice(0..max, S("x"))
    assert_equal(S("x"), s)
  end

  def test_AREF_fixed_width_large_length
    require "rbconfig/sizeof"
    len = (2 ** (RbConfig::SIZEOF["rb_len_t"] * 8 - 1) - 1) / 4 + 1
    [Encoding::UTF_32LE, Encoding::UTF_32BE].each do |enc|
      s = S("abcd".encode(enc))
      assert_equal(S("bcd".encode(enc)), s[1, len], enc.name)
      assert_equal(S("bcd".encode(enc)), s[1, len * 2], enc.name)
      assert_equal(S("bcd".encode(enc)), s.dup.slice!(1, len), enc.name)
    end
  end

  def test_AREF_invalid_encoding
    assert_equal(S("\x80"), S("A"*39+"\x80")[-1, 1])
  end

  def test_ASET # '[]='
    s = S("FooBar")
    s[0] = S('A')
    assert_equal(S("AooBar"), s)

    s[-1]= S('B')
    assert_equal(S("AooBaB"), s)
    assert_raise(IndexError) { s[-7] = S("xyz") }
    assert_equal(S("AooBaB"), s)
    s[0] = S("ABC")
    assert_equal(S("ABCooBaB"), s)

    s = S("FooBar")
    s[0,3] = S("A")
    assert_equal(S("ABar"),s)
    s[0] = S("Foo")
    assert_equal(S("FooBar"), s)
    s[-3,3] = S("Foo")
    assert_equal(S("FooFoo"), s)
    assert_raise(IndexError) { s[7,3] =  S("Bar") }
    assert_raise(IndexError) { s[-7,3] = S("Bar") }

    s = S("FooBar")
    s[0..2] = S("A")
    assert_equal(S("ABar"), s)
    s[1..3] = S("Foo")
    assert_equal(S("AFoo"), s)
    s[-4..-4] = S("Foo")
    assert_equal(S("FooFoo"), s)
    assert_raise(RangeError) { s[7..10]   = S("Bar") }
    assert_raise(RangeError) { s[-7..-10] = S("Bar") }

    s = S("FooBar")
    s[/^F../]= S("Bar")
    assert_equal(S("BarBar"), s)
    s[/..r$/] = S("Foo")
    assert_equal(S("BarFoo"), s)
    assert_raise(IndexError) { s[/xyzzy/] = S("None") }

    s[/([A-Z]..)([A-Z]..)/, 1] = S("Foo")
    assert_equal(S("FooFoo"), s)
    s[/([A-Z]..)([A-Z]..)/, 2] = S("Bar")
    assert_equal(S("FooBar"), s)
    assert_raise(IndexError) { s[/([A-Z]..)([A-Z]..)/, 3] = "None" }
    s[/([A-Z]..)([A-Z]..)/, -1] = S("Foo")
    assert_equal(S("FooFoo"), s)
    s[/([A-Z]..)([A-Z]..)/, -2] = S("Bar")
    assert_equal(S("BarFoo"), s)
    assert_raise(IndexError) { s[/([A-Z]..)([A-Z]..)/, -3] = "None" }
    assert_raise(IndexError) { s[/([A-Z]..)([A-Z]..)/, RbConfig::LIMITS["INT_MIN"]] = "None" }
    assert_equal(S("BarFoo"), s)

    s = S("FooBar")
    s[S("Foo")] = S("Bar")
    assert_equal(S("BarBar"), s)

    s = S("a string")
    s[0..s.size] = S("another string")
    assert_equal(S("another string"), s)

    o = Object.new
    def o.to_int; 2; end
    s = "foo"
    s[o] = "bar"
    assert_equal("fobar", s)

    assert_raise(ArgumentError) { "foo"[1, 2, 3] = "" }

    assert_raise(IndexError) {"foo"[RbConfig::LIMITS["LONG_MIN"]] = "l"}
  end

  def test_ASET_string_modified_during_conversion
    str = S("hello" * 100)
    obj = Object.new
    obj.define_singleton_method(:to_str) do
      str.replace("")
      "x"
    end
    assert_raise(RuntimeError) { str[/h.l/] = obj }
  end

  def test_CMP # '<=>'
    assert_equal(1, S("abcdef") <=> S("abcde"))
    assert_equal(0, S("abcdef") <=> S("abcdef"))
    assert_equal(-1, S("abcde") <=> S("abcdef"))

    assert_equal(-1, S("ABCDEF") <=> S("abcdef"))

    assert_nil(S("foo") <=> Object.new)

    o = Object.new
    def o.to_str; "bar"; end
    assert_equal(1, S("foo") <=> o)

    class << o;remove_method :to_str;end
    def o.<=>(x); nil; end
    assert_nil(S("foo") <=> o)

    class << o;remove_method :<=>;end
    def o.<=>(x); 1; end
    assert_equal(-1, S("foo") <=> o)

    class << o;remove_method :<=>;end
    def o.<=>(x); 2**100; end
    assert_equal(-1, S("foo") <=> o)
  end

  def test_EQUAL # '=='
    assert_not_equal(:foo, S("foo"))
    assert_equal(S("abcdef"), S("abcdef"))

    assert_not_equal(S("CAT"), S('cat'))
    assert_not_equal(S("CaT"), S('cAt'))
    assert_not_equal(S("cat\0""dog"), S("cat\0"))

    o = Object.new
    def o.to_str; end
    def o.==(x); false; end
    assert_equal(false, S("foo") == o)
    class << o;remove_method :==;end
    def o.==(x); true; end
    assert_equal(true, S("foo") == o)
  end

  def test_LSHIFT # '<<'
    assert_equal(S("world!"), S("world") << 33)
    assert_equal(S("world!"), S("world") << S("!"))

    s = "a"
    10.times {|i|
      s << s
      assert_equal("a" * (2 << i), s)
    }

    s = ["foo"].pack("p")
    l = s.size
    s << "bar"
    assert_equal(l + 3, s.size)

    bug = '[ruby-core:27583]'
    assert_raise(RangeError, bug) {S("a".force_encoding(Encoding::UTF_8)) << -3}
    assert_raise(RangeError, bug) {S("a".force_encoding(Encoding::UTF_8)) << -2}
    assert_raise(RangeError, bug) {S("a".force_encoding(Encoding::UTF_8)) << -1}
    assert_raise(RangeError, bug) {S("a".force_encoding(Encoding::UTF_8)) << 0x81308130}
    assert_nothing_raised {S("a".force_encoding(Encoding::GB18030)) << 0x81308130}

    s = "\x95".force_encoding(Encoding::SJIS).tap(&:valid_encoding?)
    assert_predicate(s << 0x5c, :valid_encoding?)
  end

  def test_MATCH # '=~'
    assert_equal(10,  S("FeeFieFoo-Fum") =~ /Fum$/)
    assert_equal(nil, S("FeeFieFoo-Fum") =~ /FUM$/)

    o = Object.new
    def o.=~(x); x + "bar"; end
    assert_equal("foobar", S("foo") =~ o)

    assert_raise(TypeError) { S("foo") =~ "foo" }
  end

  def test_MOD # '%'
    assert_equal(S("00123"), S("%05d") % 123)
    assert_equal(S("123  |00000001"), S("%-5s|%08x") % [123, 1])
    x = S("%3s %-4s%%foo %.0s%5d %#x%c%3.1f %b %x %X %#b %#x %#X") %
    [S("hi"),
      123,
      S("never seen"),
      456,
      0,
      ?A,
      3.0999,
      11,
      171,
      171,
      11,
      171,
      171]

    assert_equal(S(' hi 123 %foo   456 0A3.1 1011 ab AB 0b1011 0xab 0XAB'), x)
  end

  def test_MUL # '*'
    assert_equal(S("XXX"),  S("X") * 3)
    assert_equal(S("HOHO"), S("HO") * 2)
  end

  def test_PLUS # '+'
    assert_equal(S("Yodel"), S("Yo") + S("del"))
  end

  def casetest(a, b, rev=false)
    msg = proc {"#{a} should#{' not' if rev} match #{b}"}
    case a
    when b
      assert(!rev, msg)
    else
      assert(rev, msg)
    end
  end

  def test_VERY_EQUAL # '==='
    # assert_equal(true, S("foo") === :foo)
    casetest(S("abcdef"), S("abcdef"))

    casetest(S("CAT"), S('cat'), true) # Reverse the test - we don't want to
    casetest(S("CaT"), S('cAt'), true) # find these in the case.
  end

  def test_capitalize
    assert_equal(S("Hello"),  S("hello").capitalize)
    assert_equal(S("Hello"),  S("hELLO").capitalize)
    assert_equal(S("123abc"), S("123ABC").capitalize)
  end

  def test_capitalize!
    a = S("hello"); a.capitalize!
    assert_equal(S("Hello"), a)

    a = S("hELLO"); a.capitalize!
    assert_equal(S("Hello"), a)

    a = S("123ABC"); a.capitalize!
    assert_equal(S("123abc"), a)

    assert_equal(nil,         S("123abc").capitalize!)
    assert_equal(S("123abc"), S("123ABC").capitalize!)
    assert_equal(S("Abc"),    S("ABC").capitalize!)
    assert_equal(S("Abc"),    S("abc").capitalize!)
    assert_equal(nil,         S("Abc").capitalize!)

    a = S("hello")
    b = a.dup
    assert_equal(S("Hello"), a.capitalize!)
    assert_equal(S("hello"), b)

  end

  Bug2463 = '[ruby-dev:39856]'
  def test_center
    assert_equal(S("hello"),       S("hello").center(4))
    assert_equal(S("   hello   "), S("hello").center(11))
    assert_equal(S("ababaababa"), S("").center(10, "ab"), Bug2463)
    assert_equal(S("ababaababab"), S("").center(11, "ab"), Bug2463)
    r = S("").force_encoding(Encoding::UTF_16BE).center(1000, "a")
    assert_equal(Encoding::UTF_8, r.encoding)
    assert_equal("a" * 1000, r.b)
  end

  def test_chomp
    verbose, $VERBOSE = $VERBOSE, nil

    assert_equal(S("hello"), S("hello").chomp("\n"))
    assert_equal(S("hello"), S("hello\n").chomp("\n"))
    save = $/

    $/ = "\n"

    assert_equal(S("hello"), S("hello").chomp)
    assert_equal(S("hello"), S("hello\n").chomp)

    $/ = "!"
    assert_equal(S("hello"), S("hello").chomp)
    assert_equal(S("hello"), S("hello!").chomp)
    $/ = save

    assert_equal(S("a").hash, S("a\u0101").chomp(S("\u0101")).hash, '[ruby-core:22414]')

    s = S("hello")
    assert_equal("hel", s.chomp('lo'))
    assert_equal("hello", s)

    s = S("hello")
    assert_equal("hello", s.chomp('he'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b}", s.chomp("\u{3061 306f}"))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b 3061 306f}", s.chomp('lo'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal("hello", s.chomp("\u{3061 306f}"))
    assert_equal("hello", s)

    # skip if argument is a broken string
    s = S("\xe3\x81\x82")
    assert_equal("\xe3\x81\x82", s.chomp("\x82"))
    assert_equal("\xe3\x81\x82", s)

    s = S("\x95\x5c").force_encoding("Shift_JIS")
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s.chomp("\x5c"))
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s)

    # clear coderange
    s = S("hello\u{3053 3093}")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.chomp("\u{3053 3093}"), :ascii_only?)

    # argument should be converted to String
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("abb", s.chomp(klass.new))
    assert_equal("abba", s)

    # chomp removes any of "\n", "\r\n", "\r" when "\n" is specified
    s = "foo\n"
    assert_equal("foo", s.chomp("\n"))
    s = "foo\r\n"
    assert_equal("foo", s.chomp("\n"))
    s = "foo\r"
    assert_equal("foo", s.chomp("\n"))

    # capacity forces a heap buffer, so a read before the receiver leaves it
    WIDE_ENCODINGS.each do |enc|
      ["A", "AB", "ABC"].each do |bytes|
        s = S(capacity: 4096)
        s << bytes
        s.force_encoding(enc)
        label = "#{enc.name} #{bytes.bytesize}"
        assert_equal(bytes.b, s.chomp.b, label)
        assert_equal(bytes.b, s.chomp("").b, label)
        assert_nil(s.chomp!, label)
      end
    end
  ensure
    $/ = save
    $VERBOSE = verbose
  end

  def test_chomp!
    verbose, $VERBOSE = $VERBOSE, nil

    a = S("hello")
    a.chomp!(S("\n"))

    assert_equal(S("hello"), a)
    assert_equal(nil, a.chomp!(S("\n")))

    a = S("hello\n")
    a.chomp!(S("\n"))
    assert_equal(S("hello"), a)
    save = $/

    $/ = "\n"
    a = S("hello")
    a.chomp!
    assert_equal(S("hello"), a)

    a = S("hello\n")
    a.chomp!
    assert_equal(S("hello"), a)

    $/ = "!"
    a = S("hello")
    a.chomp!
    assert_equal(S("hello"), a)

    a="hello!"
    a.chomp!
    assert_equal(S("hello"), a)

    $/ = save

    a = S("hello\n")
    b = a.dup
    assert_equal(S("hello"), a.chomp!)
    assert_equal(S("hello\n"), b)

    s = "foo\r\n"
    s.chomp!
    assert_equal("foo", s)

    s = "foo\r"
    s.chomp!
    assert_equal("foo", s)

    s = "foo\r\n"
    s.chomp!("")
    assert_equal("foo", s)

    s = "foo\r"
    s.chomp!("")
    assert_equal("foo\r", s)

    assert_equal(S("a").hash, S("a\u0101").chomp!(S("\u0101")).hash, '[ruby-core:22414]')

    s = S("").freeze
    assert_raise_with_message(FrozenError, /frozen/) {s.chomp!}
    $VERBOSE = nil # EnvUtil.suppress_warning resets $VERBOSE to the original state

    s = S("ax")
    o = Struct.new(:s).new(s)
    def o.to_str
      s.freeze
      "x"
    end
    assert_raise_with_message(FrozenError, /frozen/) {s.chomp!(o)}
    $VERBOSE = nil # EnvUtil.suppress_warning resets $VERBOSE to the original state

    s = S("hello")
    assert_equal("hel", s.chomp!('lo'))
    assert_equal("hel", s)

    s = S("hello")
    assert_equal(nil, s.chomp!('he'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b}", s.chomp!("\u{3061 306f}"))
    assert_equal("\u{3053 3093 306b}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal(nil, s.chomp!('lo'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal(nil, s.chomp!("\u{3061 306f}"))
    assert_equal("hello", s)

    # skip if argument is a broken string
    s = S("\xe3\x81\x82")
    assert_equal(nil, s.chomp!("\x82"))
    assert_equal("\xe3\x81\x82", s)

    s = S("\x95\x5c").force_encoding("Shift_JIS")
    assert_equal(nil, s.chomp!("\x5c"))
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s)

    # clear coderange
    s = S("hello\u{3053 3093}")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.chomp!("\u{3053 3093}"), :ascii_only?)

    # argument should be converted to String
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("abb", s.chomp!(klass.new))
    assert_equal("abb", s)

    # chomp removes any of "\n", "\r\n", "\r" when "\n" is specified
    s = "foo\n"
    assert_equal("foo", s.chomp!("\n"))
    s = "foo\r\n"
    assert_equal("foo", s.chomp!("\n"))
    s = "foo\r"
    assert_equal("foo", s.chomp!("\n"))

    assert_raise(ArgumentError) {String.new.chomp!("", "")}
  ensure
    $/ = save
    $VERBOSE = verbose
  end

  def test_chop
    assert_equal(S("hell"),    S("hello").chop)
    assert_equal(S("hello"),   S("hello\r\n").chop)
    assert_equal(S("hello\n"), S("hello\n\r").chop)
    assert_equal(S(""),        S("\r\n").chop)
    assert_equal(S(""),        S("").chop)
    assert_equal(S("a").hash,  S("a\u00d8").chop.hash)
  end

  def test_chop!
    a = S("hello").chop!
    assert_equal(S("hell"), a)

    a = S("hello\r\n").chop!
    assert_equal(S("hello"), a)

    a = S("hello\n\r").chop!
    assert_equal(S("hello\n"), a)

    a = S("\r\n").chop!
    assert_equal(S(""), a)

    a = S("").chop!
    assert_nil(a)

    a = S("a\u00d8")
    a.chop!
    assert_equal(S("a").hash, a.hash)

    a = S("hello\n")
    b = a.dup
    assert_equal(S("hello"),   a.chop!)
    assert_equal(S("hello\n"), b)
  end

  def test_clone
    for frozen in [ false, true ]
      a = S("Cool")
      a.freeze if frozen
      b = a.clone

      assert_equal(a, b)
      assert_not_same(a, b)
      assert_equal(a.frozen?, b.frozen?)
    end

    assert_equal("", File.read(IO::NULL).clone, '[ruby-dev:32819] reported by Kazuhiro NISHIYAMA')
  end

  def test_concat
    assert_equal(S("world!"), S("world").concat(33))
    assert_equal(S("world!"), S("world").concat(S('!')))
    b = S("sn")
    assert_equal(S("snsnsn"), b.concat(b, b))

    bug7090 = '[ruby-core:47751]'
    result = S("").force_encoding(Encoding::UTF_16LE)
    result << 0x0300
    expected = S("\u0300".encode(Encoding::UTF_16LE))
    assert_equal(expected, result, bug7090)
    assert_raise(TypeError) { S('foo') << :foo }
    assert_raise(FrozenError) { S('foo').freeze.concat('bar') }
  end

  def test_concat_codepoint_incomplete_char
    # These encode to an incomplete character; validating them used to read
    # one byte past the encoded bytes.
    {
      "GBK" => 0x81, "GB18030" => 0x81, "EUC-JP" => 0x8FA1, "EUC-TW" => 0x8E,
      "UTF-16LE" => 0xD800, "UTF-16BE" => 0xDBFF, "CESU-8" => 0xD800,
    }.each do |enc, code|
      str = S("", encoding: enc)
      assert_raise(RangeError, enc) { str << code }
      assert_equal(S("", encoding: enc), str, enc)
      assert_raise(RangeError, enc) { code.chr(enc) }
    end

    assert_equal("あ".encode("GBK"), S("", encoding: "GBK") << 0xA4A2)
    assert_equal("\u{10000}".encode("UTF-16LE"), S("", encoding: "UTF-16LE") << 0x10000)
  end

  def test_concat_literals
    s=S("." * 50)
    assert_equal(Encoding::UTF_8, "#{s}x".encoding)
  end

  def test_string_interpolations_across_heaps_get_embedded
    omit if GC::INTERNAL_CONSTANTS[:HEAP_COUNT] == 1

    require 'objspace'
    base_slot_size = 64
    small_obj_size = (base_slot_size / 2)
    large_obj_size = base_slot_size * 2

    a = "a" * small_obj_size
    b = "a" * large_obj_size

    res = "#{a}, #{b}"
    dump_res = ObjectSpace.dump(res)
    dump_orig = ObjectSpace.dump(a)
    new_slot_size = Integer(dump_res.match(/"slot_size":(\d+)/)[1])
    orig_slot_size = Integer(dump_orig.match(/"slot_size":(\d+)/)[1])

    assert_match(/"embedded":true/, dump_res)
    assert_operator(new_slot_size, :>, orig_slot_size)
  end

  def test_count
    a = S("hello world")
    assert_equal(5, a.count(S("lo")))
    assert_equal(2, a.count(S("lo"), S("o")))
    assert_equal(4, a.count(S("hello"), S("^l")))
    assert_equal(4, a.count(S("ej-m")))
    assert_equal(0, S("y").count(S("a\\-z")))
    assert_equal(5, S("abc\u{3042 3044 3046}").count("^a"))
    assert_equal(1, S("abc\u{3042 3044 3046}").count("\u3042"))
    assert_equal(5, S("abc\u{3042 3044 3046}").count("^\u3042"))
    assert_equal(2, S("abc\u{3042 3044 3046}").count("a-z", "^a"))
    assert_equal(0, S("abc\u{3042 3044 3046}").count("a", "\u3042"))
    assert_equal(0, S("abc\u{3042 3044 3046}").count("\u3042", "a"))
    assert_equal(0, S("abc\u{3042 3044 3046}").count("\u3042", "\u3044"))
    assert_equal(4, S("abc\u{3042 3044 3046}").count("^a", "^\u3044"))
    assert_equal(4, S("abc\u{3042 3044 3046}").count("^\u3044", "^a"))
    assert_equal(4, S("abc\u{3042 3044 3046}").count("^\u3042", "^\u3044"))

    assert_raise(ArgumentError) { S("foo").count }
  end

  def crypt_supports_des_crypt?
    /openbsd/ !~ RUBY_PLATFORM
  end

  def test_crypt
    if crypt_supports_des_crypt?
      pass      = "aaGUC/JkO9/Sc"
      good_salt = "aa"
      bad_salt  = "ab"
    else
      pass      = "$2a$04$0WVaz0pV3jzfZ5G5tpmHWuBQGbkjzgtSc3gJbmdy0GAGMa45MFM2."
      good_salt = "$2a$04$0WVaz0pV3jzfZ5G5tpmHWu"
      bad_salt  = "$2a$04$0WVaz0pV3jzfZ5G5tpmHXu"
    end
    assert_equal(S(pass), S("mypassword").crypt(S(good_salt)))
    assert_not_equal(S(pass), S("mypassword").crypt(S(bad_salt)))
    assert_raise(ArgumentError) {S("mypassword").crypt(S(""))}
    assert_raise(ArgumentError) {S("mypassword").crypt(S("\0a"))}
    assert_raise(ArgumentError) {S("mypassword").crypt(S("a\0"))}
    assert_raise(ArgumentError) {S("poison\u0000null").crypt(S("aa"))}
    WIDE_ENCODINGS.each do |enc|
      assert_raise(ArgumentError) {S("mypassword").crypt(S("aa".encode(enc)))}
      assert_raise(ArgumentError) {S("mypassword".encode(enc)).crypt(S("aa"))}
    end

    if @cls == String
      assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", samples: 2..100)
      s = ''
      salt = -""#{(crypt_supports_des_crypt? ? '..' : good_salt).dump}
      begin;
        10.times { s.crypt(salt).clear  }
      end;
    end
  end

  def test_delete
    assert_equal(S("heo"),  S("hello").delete(S("l"), S("lo")))
    assert_equal(S("he"),   S("hello").delete(S("lo")))
    assert_equal(S("hell"), S("hello").delete(S("aeiou"), S("^e")))
    assert_equal(S("ho"),   S("hello").delete(S("ej-m")))

    assert_equal(S("a").hash, S("a\u0101").delete("\u0101").hash, '[ruby-talk:329267]')
    assert_equal(true, S("a\u0101").delete("\u0101").ascii_only?)
    assert_equal(true, S("a\u3041").delete("\u3041").ascii_only?)
    assert_equal(false, S("a\u3041\u3042").delete("\u3041").ascii_only?)

    assert_equal("a", S("abc\u{3042 3044 3046}").delete("^a"))
    assert_equal("bc\u{3042 3044 3046}", S("abc\u{3042 3044 3046}").delete("a"))
    assert_equal("\u3042", S("abc\u{3042 3044 3046}").delete("^\u3042"))

    bug6160 = '[ruby-dev:45374]'
    assert_equal("", S('\\').delete('\\'), bug6160)
  end

  def test_delete!
    a = S("hello")
    a.delete!(S("l"), S("lo"))
    assert_equal(S("heo"), a)

    a = S("hello")
    a.delete!(S("lo"))
    assert_equal(S("he"), a)

    a = S("hello")
    a.delete!(S("aeiou"), S("^e"))
    assert_equal(S("hell"), a)

    a = S("hello")
    a.delete!(S("ej-m"))
    assert_equal(S("ho"), a)

    a = S("hello")
    assert_nil(a.delete!(S("z")))

    a = S("hello")
    b = a.dup
    a.delete!(S("lo"))
    assert_equal(S("he"), a)
    assert_equal(S("hello"), b)

    a = S("hello")
    a.delete!(S("^el"))
    assert_equal(S("ell"), a)

    assert_raise(ArgumentError) { S("foo").delete! }
  end


  def test_downcase
    assert_equal(S("hello"), S("helLO").downcase)
    assert_equal(S("hello"), S("hello").downcase)
    assert_equal(S("hello"), S("HELLO").downcase)
    assert_equal(S("abc hello 123"), S("abc HELLO 123").downcase)
    assert_equal(S("h\0""ello"), S("h\0""ELLO").downcase)
  end

  def test_downcase!
    a = S("helLO")
    b = a.dup
    assert_equal(S("hello"), a.downcase!)
    assert_equal(S("hello"), a)
    assert_equal(S("helLO"), b)

    a=S("hello")
    assert_nil(a.downcase!)
    assert_equal(S("hello"), a)

    a = S("h\0""ELLO")
    b = a.dup
    assert_equal(S("h\0""ello"), a.downcase!)
    assert_equal(S("h\0""ello"), a)
    assert_equal(S("h\0""ELLO"), b)
  end

  def test_dump
    a= S("Test") << 1 << 2 << 3 << 9 << 13 << 10
    assert_equal(S('"Test\\x01\\x02\\x03\\t\\r\\n"'), a.dump)
    b= S("\u{7F}")
    assert_equal(S('"\\x7F"'), b.dump)
    b= S("\u{AB}")
    assert_equal(S('"\\u00AB"'), b.dump)
    b= S("\u{ABC}")
    assert_equal(S('"\\u0ABC"'), b.dump)
    b= S("\uABCD")
    assert_equal(S('"\\uABCD"'), b.dump)
    b= S("\u{ABCDE}")
    assert_equal(S('"\\u{ABCDE}"'), b.dump)
    b= S("\u{10ABCD}")
    assert_equal(S('"\\u{10ABCD}"'), b.dump)
  end

  def test_undump
    a = S("Test") << 1 << 2 << 3 << 9 << 13 << 10
    assert_equal(a, S('"Test\\x01\\x02\\x03\\t\\r\\n"').undump)
    assert_equal(S("\\ca"), S('"\\ca"').undump)
    assert_equal(S("\u{7F}"), S('"\\x7F"').undump)
    assert_equal(S("\u{7F}A"), S('"\\x7FA"').undump)
    assert_equal(S("\u{AB}"), S('"\\u00AB"').undump)
    assert_equal(S("\u{ABC}"), S('"\\u0ABC"').undump)
    assert_equal(S("\uABCD"), S('"\\uABCD"').undump)
    assert_equal(S("\u{ABCDE}"), S('"\\u{ABCDE}"').undump)
    assert_equal(S("\u{10ABCD}"), S('"\\u{10ABCD}"').undump)
    assert_equal(S("\u{ABCDE 10ABCD}"), S('"\\u{ABCDE 10ABCD}"').undump)
    assert_equal(S(""), S('"\\u{}"').undump)
    assert_equal(S(""), S('"\\u{  }"').undump)

    assert_equal(S("\u3042".encode("sjis")), S('"\x82\xA0"'.force_encoding("sjis")).undump)
    assert_equal(S("\u8868".encode("sjis")), S("\"\\x95\\\\\"".force_encoding("sjis")).undump)

    assert_equal(S("äöü"), S('"\u00E4\u00F6\u00FC"').undump)
    assert_equal(S("äöü"), S('"\xC3\xA4\xC3\xB6\xC3\xBC"').undump)

    assert_equal(Encoding::UTF_8, S('"\\u3042"').encode(Encoding::EUC_JP).undump.encoding)

    assert_equal("abc".encode(Encoding::UTF_16LE),
                 S('"a\x00b\x00c\x00".force_encoding("UTF-16LE")').undump)

    assert_equal('\#', S('"\\\\#"').undump)
    assert_equal('\#{', S('"\\\\\#{"').undump)

    assert_undump("\0\u{ABCD}")
    assert_undump(S('"\x00\u3042"'.force_encoding("SJIS")))
    assert_undump(S('"\u3042\x7E"'.force_encoding("SJIS")))

    assert_raise(RuntimeError) { S('\u3042').undump }
    assert_raise(RuntimeError) { S('"\x82\xA0\u3042"'.force_encoding("SJIS")).undump }
    assert_raise(RuntimeError) { S('"\u3042\x82\xA0"'.force_encoding("SJIS")).undump }
    assert_raise(RuntimeError) { S('"".force_encoding()').undump }
    assert_raise(RuntimeError) { S('"".force_encoding("').undump }
    assert_raise(RuntimeError) { S('"".force_encoding("UTF-8').undump }
    assert_raise(RuntimeError) { S('"".force_encoding("UNKNOWN")').undump }
    assert_raise(RuntimeError) { S('"\u3042".force_encoding("UTF-16LE")').undump }
    assert_raise(RuntimeError) { S('"\x00\x00".force_encoding("UTF-16LE")"').undump }
    assert_raise(RuntimeError) { S('"\x00\x00".force_encoding("'+("a"*9999999)+'")"').undump }
    assert_raise(RuntimeError) { S(%("\u00E4")).undump }
    assert_raise(RuntimeError) { S('"').undump }
    assert_raise(RuntimeError) { S('"""').undump }
    assert_raise(RuntimeError) { S('""""').undump }

    assert_raise(RuntimeError) { S('"a').undump }
    assert_raise(RuntimeError) { S('"\u"').undump }
    assert_raise(RuntimeError) { S('"\u{"').undump }
    assert_raise(RuntimeError) { S('"\u304"').undump }
    assert_raise(RuntimeError) { S('"\u304Z"').undump }
    assert_raise(RuntimeError) { S('"\udfff"').undump }
    assert_raise(RuntimeError) { S('"\u{dfff}"').undump }
    assert_raise(RuntimeError) { S('"\u{3042"').undump }
    assert_raise(RuntimeError) { S('"\u{3042 "').undump }
    assert_raise(RuntimeError) { S('"\u{110000}"').undump }
    assert_raise(RuntimeError) { S('"\u{1234567}"').undump }
    assert_raise(RuntimeError) { S('"\x"').undump }
    assert_raise(RuntimeError) { S('"\xA"').undump }
    assert_raise(RuntimeError) { S('"\\"').undump }
    assert_raise(RuntimeError) { S(%("\0")).undump }
    assert_raise_with_message(RuntimeError, /invalid/) {
      S('"\\u{007F}".xxxxxx').undump
    }
  end

  def test_undump_gc_compact_stress
    a = S("Test") << 1 << 2 << 3 << 9 << 13 << 10
    EnvUtil.under_gc_compact_stress do
      assert_equal(a, S('"Test\\x01\\x02\\x03\\t\\r\\n"').undump)
    end

    EnvUtil.under_gc_compact_stress do
      assert_equal(S("\u{ABCDE 10ABCD}"), S('"\\u{ABCDE 10ABCD}"').undump)
    end
  end

  def test_dup
    for frozen in [ false, true ]
      a = S("hello")
      a.freeze if frozen
      b = a.dup

      assert_equal(a, b)
      assert_not_same(a, b)
      assert_not_predicate(b, :frozen?)
    end
  end

  class StringWithIVSet < String
    def set_iv
      @foo = 1
    end
  end

  def test_ivar_set_after_frozen_dup
    str = StringWithIVSet.new.freeze
    str.dup.set_iv
    assert_raise(FrozenError) { str.set_iv }
  end

  def test_each
    verbose, $VERBOSE = $VERBOSE, nil

    save = $/
    $/ = "\n"
    res=[]
    S("hello\nworld").lines.each {|x| res << x}
    assert_equal(S("hello\n"), res[0])
    assert_equal(S("world"),   res[1])

    res=[]
    S("hello\n\n\nworld").lines(S('')).each {|x| res << x}
    assert_equal(S("hello\n\n"), res[0])
    assert_equal(S("world"),     res[1])

    $/ = "!"
    res=[]
    S("hello!world").lines.each {|x| res << x}
    assert_equal(S("hello!"), res[0])
    assert_equal(S("world"),  res[1])
  ensure
    $/ = save
    $VERBOSE = verbose
  end

  def test_each_byte
    s = S("ABC")

    res = []
    assert_equal s.object_id, s.each_byte {|x| res << x }.object_id
    assert_equal(65, res[0])
    assert_equal(66, res[1])
    assert_equal(67, res[2])

    assert_equal 65, s.each_byte.next
  end

  def test_bytes
    s = S("ABC")
    assert_equal [65, 66, 67], s.bytes

    res = []
    assert_equal s.object_id, s.bytes {|x| res << x }.object_id
    assert_equal(65, res[0])
    assert_equal(66, res[1])
    assert_equal(67, res[2])
    s = S("ABC")
    res = []
    assert_same s, s.bytes {|x| res << x }
    assert_equal [65, 66, 67], res
  end

  def test_getbyte
    s = S('foo')
    assert_equal(102, s.getbyte(0))
    assert_equal(111, s.getbyte(2))
    assert_equal(102, s.getbyte(-3))
    assert_nil(s.getbyte(3))
    assert_nil(s.getbyte(-4))
    assert_nil(S('').getbyte(0))
    assert_nil(S('').getbyte(-1))
  end

  def test_setbyte
    s = S('xyzzy')
    assert_equal(129, s.setbyte(2, 129))
    assert_equal(S("xy\x81zy").force_encoding(s.encoding), s)

    s = S('foo')
    s.setbyte(-3, 98)
    assert_equal(S('boo').force_encoding(s.encoding), s)

    assert_raise(IndexError) { S('foo').setbyte(3, 0) }
    assert_raise(IndexError) { S('foo').setbyte(-4, 0) }

    assert_raise(FrozenError) { S('foo').freeze.setbyte(0, 0x61) }
  end

  def test_setbyte_shrink_during_conversion
    s = S('a' * 10_000_000)
    obj = Object.new
    obj.define_singleton_method(:to_int) do
      s.clear
      s.concat("x" * 50)
      0
    end
    assert_raise(IndexError) { s.setbyte(9_999_999, obj) }
  end

  def test_bit_get
    s = S("\xAA\x80")
    assert_equal(0, s.bit_get(0))
    assert_equal(1, s.bit_get(1))
    assert_equal(1, s.bit_get(7))
    assert_equal(1, s.bit_get(0, lsb_first: false))
    assert_equal(0, s.bit_get(1, lsb_first: false))
    assert_equal(1, s.bit_get(8, lsb_first: false))
    assert_nil(s.bit_get(16))
    assert_raise(IndexError) { s.bit_get(-1) }
    assert_raise(ArgumentError) { s.bit_get(2**100) }
    assert_raise(ArgumentError) { s.bit_get(0, lsb_first: nil) }
  end

  def test_bit_set_p
    s = S("\xAA\x80")
    assert_equal(false, s.bit_set?(0))
    assert_equal(true, s.bit_set?(1))
    assert_equal(true, s.bit_set?(7))
    assert_equal(true, s.bit_set?(0, lsb_first: false))
    assert_equal(false, s.bit_set?(1, lsb_first: false))
    assert_equal(true, s.bit_set?(8, lsb_first: false))
    assert_nil(s.bit_set?(16))
    assert_raise(IndexError) { s.bit_set?(-1) }
    assert_raise(ArgumentError) { s.bit_set?(2**100) }
    assert_raise(ArgumentError) { s.bit_set?(0, lsb_first: nil) }
  end

  def test_bit_set_clear_flip
    s = S("\x00")
    assert_same(s, s.bit_set(1))
    assert_equal(S("\x02"), s)
    assert_same(s, s.bit_clear(1))
    assert_equal(S("\x00"), s)
    assert_same(s, s.bit_flip(1))
    assert_equal(S("\x02"), s)
    assert_same(s, s.bit_flip(1))
    assert_equal(S("\x00"), s)

    s.bit_set(1, lsb_first: false)
    assert_equal(S("\x40"), s)
    s.bit_clear(1, lsb_first: false)
    assert_equal(S("\x00"), s)

    s = S("\x00\x00")
    s.bit_set(8, lsb_first: false)
    assert_equal(S("\x00\x80"), s)
    s.bit_clear(8, lsb_first: false)
    assert_equal(S("\x00\x00"), s)
    s.bit_flip(8, lsb_first: false)
    assert_equal(S("\x00\x80"), s)

    assert_raise(IndexError) { S("\x00").bit_set(8) }
    assert_raise(IndexError) { S("\x00").bit_set(-1) }
    assert_raise(IndexError) { S("\x00").bit_clear(8) }
    assert_raise(IndexError) { S("\x00").bit_clear(-1) }
    assert_raise(IndexError) { S("\x00").bit_flip(8) }
    assert_raise(IndexError) { S("\x00").bit_flip(-1) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0, lsb_first: nil) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_set(0) }

    shared = S("fooXbar").split(S("X")).last
    shared.bit_set(0)
    assert_equal(S("car"), shared)
  end

  def test_bit_set_clear_flip_region
    s = S("\x00\x00")
    assert_same(s, s.bit_set(4, 8))
    assert_equal(S("\xF0\x0F"), s)
    s = S("\x00\x00")
    s.bit_set(4..11)
    assert_equal(S("\xF0\x0F"), s)
    s = S("\xFF\xFF")
    assert_same(s, s.bit_clear(4, 8))
    assert_equal(S("\x0F\xF0"), s)
    s = S("\xFF\xFF")
    s.bit_clear(4..11)
    assert_equal(S("\x0F\xF0"), s)
    s = S("\x00\xFF")
    assert_same(s, s.bit_flip(4, 8))
    assert_equal(S("\xF0\xF0"), s)
    s = S("\x00\xFF")
    s.bit_flip(4..11)
    assert_equal(S("\xF0\xF0"), s)

    # Range variants
    s = S("\x00")
    s.bit_set(0...8)
    assert_equal(S("\xFF"), s)
    s = S("\x00\x00")
    s.bit_set(8..)
    assert_equal(S("\x00\xFF"), s)
    s = S("\x00")
    s.bit_set(..3)
    assert_equal(S("\x0F"), s)
    s = S("\x00")
    s.bit_set(nil..nil)
    assert_equal(S("\xFF"), s)

    # A region spanning several bytes exercises the byte-fill path.
    s = S("\x00" * 5)
    s.bit_set(4, 32)
    assert_equal(S("\xF0\xFF\xFF\xFF\x0F"), s)
    s.bit_flip(0..)
    assert_equal(S("\x0F\x00\x00\x00\xF0"), s)

    # One-bit and zero-bit forms
    s = S("\x00")
    s.bit_set(3, 1)
    assert_equal(S("\x08"), s)
    s = S("\xAA")
    assert_same(s, s.bit_set(0, 0))
    s.bit_clear(0, 0)
    s.bit_flip(0, 0)
    assert_equal(S("\xAA"), s)
    s = S("\x00")
    assert_same(s, s.bit_set(8..))  # empty region at the very end
    s.bit_set(8, 0)
    s.bit_set(0...0)
    assert_equal(S("\x00"), s)

    # lsb_first: false interprets the same logical positions MSB-first.
    s = S("\x00\x00")
    s.bit_set(6..9, lsb_first: false)
    assert_equal(S("\x03\xC0"), s)
    s = S("\x00\x00")
    s.bit_set(6, 4, lsb_first: false)
    assert_equal(S("\x03\xC0"), s)

    # Writes do not clamp: any part of the region outside self raises.
    assert_raise(IndexError) { S("\x00").bit_set(0, 9) }
    assert_raise(IndexError) { S("\x00").bit_set(8, 1) }
    assert_raise(IndexError) { S("\x00").bit_set(0..8) }
    assert_raise(IndexError) { S("\x00").bit_set(0...9) }
    assert_raise(IndexError) { S("\x00").bit_set(8..8) }
    assert_raise(IndexError) { S("\x00").bit_set(9..) }
    # An empty region is no exception when it begins past the end.
    assert_raise(IndexError) { S("\x00").bit_set(9, 0) }
    assert_raise(IndexError) { S("\x00").bit_set(9...9) }
    assert_raise(IndexError) { S("\x00").bit_clear(9, 0) }
    assert_raise(IndexError) { S("\x00").bit_flip(9, 0) }
    assert_raise(IndexError) { S("\x00").bit_clear(0..100) }
    assert_raise(IndexError) { S("\x00").bit_flip(0..100) }
    assert_raise(IndexError) { S("").bit_set(0..7) }
    assert_raise(IndexError) { S("\x00").bit_set(..-1) }
    assert_raise(IndexError) { S("\x00").bit_set(-1..2) }
    assert_raise(IndexError) { S("\x00").bit_set(2**62, 1) }
    assert_raise(IndexError) { S("\x00").bit_set(2**62..2**62 + 4) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0, -1) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0, 2**100) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0..2**100) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0..3, 4) }
    # An explicit nil is an argument, not an omitted one.
    assert_raise(TypeError) { S("\x00").bit_set(0, nil) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0..3, nil) }
    assert_raise(ArgumentError) { S("\x00").bit_set(0..3, lsb_first: nil) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_set(0..3) }
    # A zero-length write still requires a mutable receiver, but an
    # out-of-range region is detected before the frozen check.
    assert_raise(FrozenError) { S("\x00").freeze.bit_set(0, 0) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_clear(0...0) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_flip(8..) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_set(9, 0) }

    # Copy-on-write: mutating must not affect a shared sibling.
    shared = S("fooXbar").split(S("X")).last
    shared.bit_set(0..7)
    assert_equal(S("\xFFar").b, shared.b)
  end

  def test_bit_set_single_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_set, 7000 * 8)
  end

  def test_bit_clear_single_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_clear, 7000 * 8)
  end

  def test_bit_flip_single_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_flip, 7000 * 8)
  end

  def test_bit_set_region_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_set, 7000 * 8, 2)
  end

  def test_bit_clear_region_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_clear, 7000 * 8, 2)
  end

  def test_bit_flip_region_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_flip, 7000 * 8, 2)
  end

  def test_bit_set_range_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_set, (7000 * 8)..(7100 * 8))
  end

  def test_bit_clear_range_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_clear, (7000 * 8)..(7100 * 8))
  end

  def test_bit_flip_range_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_flip, (7000 * 8)..(7100 * 8))
  end

  def test_setbyte_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:setbyte, 7000, 0)
    assert_bit_op_chilled_string_warning(:setbyte, -7000, 0)
  end

  def test_concat_chilled_string_warning
    return unless @cls == String

    target = eval('"abcdefghij"')
    EnvUtil.with_chilled_string_warning(proc {target.replace("\xff\xfe\xfd".b)}) do
      target << target
      assert_equal("\xff\xfe\xfd\xff\xfe\xfd".b, target)
    end
  end

  def test_initialize_capacity_chilled_string_warning
    return unless @cls == String

    target = eval('"abcd"')
    EnvUtil.with_chilled_string_warning(proc {target.force_encoding(Encoding::UTF_32BE)}) do
      target.__send__(:initialize, capacity: 4096)
      target << ("\0\0\0D" * 1024).force_encoding(Encoding::UTF_32BE)
      assert_equal(Encoding::UTF_32BE, target.encoding)
      assert_equal(4096, target.bytesize)
    end
  end

  def test_append_as_bytes_chilled_string_warning
    return unless @cls == String
    # The argument grows inside the chilled string warning: the capacity
    # reserved for the append must match what is actually copied.

    target = eval('"abcdefghij"') # chilled string
    value = "x" * 200
    EnvUtil.with_chilled_string_warning(proc {value.replace("w" * 100_000)}) do
      target.append_as_bytes(value, 0x41, value)
      assert_equal("abcdefghij" + "w" * 100_000 + "A" + "w" * 100_000, target)
    end
  end

  def assert_bit_op_chilled_string_warning(op, *args)
    target = eval(<<~STR)       # chilled string
    "#{("A"*63+"\n")*128}"      # 64*128 = 8192
    STR
    EnvUtil.with_chilled_string_warning(proc {target.clear; target << ("B" * 1024)}) do
      assert_raise(IndexError) {target.__send__(op, *args)}
    end
  end

  def test_modify_chilled_string_in_warning
    target = eval('"abcdefghij"')
    EnvUtil.with_chilled_string_warning(proc {target.replace("B" * 1_000)}) do
      target[0, 2] = ""
      assert_equal("B" * 998, target)
    end
  end

  def test_bit_error_messages
    # A message shows the offending Fixnum, as "index 5 out of string" does.
    assert_raise_with_message(IndexError, "bit offset 8 out of string") { S("\x00").bit_set(8) }
    assert_raise_with_message(IndexError, "bit offset -1 out of string") { S("\x00").bit_clear(-1) }
    assert_raise_with_message(IndexError, "bit offset -1 out of string") { S("\x00").bit_get(-1) }
    assert_raise_with_message(IndexError, "bit offset 9 out of string") { S("\x00").bit_set(9, 0) }
    assert_raise_with_message(IndexError, "bit offset 4 with length 8 out of string") { S("\x00").bit_set(4, 8) }
    assert_raise_with_message(IndexError, "bit offset 8 with length 1 out of string") { S("\x00").bit_flip(8, 1) }
    assert_raise_with_message(IndexError, "bit range 4..11 out of string") { S("\x00").bit_set(4..11) }
    assert_raise_with_message(IndexError, "bit range 9.. out of string") { S("\x00").bit_clear(9..) }
    assert_raise_with_message(IndexError, "bit range ..-1 out of string") { S("\x00").bit_set(..-1) }
    assert_raise_with_message(IndexError, "bit range -2..3 out of string") { S("\x00").bit_count(-2..3) }
    assert_raise_with_message(IndexError, "bit range -1.. out of string") { S("\x00").bit_index(1, -1..) }
    assert_raise_with_message(ArgumentError, "negative bit length -1") { S("\x00").bit_set(0, -1) }
    assert_raise_with_message(ArgumentError, "negative bit length -1") { S("\x00").bit_count(0, -1) }
    assert_raise_with_message(IndexError, "bit offset #{2**63} out of string") { S("\x00").bit_set(2**63) }

    # bit_put uses the same messages.
    assert_raise_with_message(IndexError, "bit offset 8 out of string") { S("\x00").bit_put(8, 1) }
    assert_raise_with_message(IndexError, "bit offset -1 out of string") { S("\x00").bit_put(-1, 1) }
    assert_raise_with_message(IndexError, "bit offset 9 out of string") { S("\x00").bit_put(9, 0, 0) }
    assert_raise_with_message(IndexError, "bit offset 4 with length 8 out of string") { S("\x00").bit_put(4, 8, 0) }
    assert_raise_with_message(IndexError, "bit offset 8 with length 1 out of string") { S("\x00").bit_put(8, 1, 0) }
    assert_raise_with_message(IndexError, "bit range 4..11 out of string") { S("\x00").bit_put(4..11, 0) }
    assert_raise_with_message(ArgumentError, "negative bit length -1") { S("\x00").bit_put(0, -1, 0) }

    # A message does not expand a Bignum that is out of the uint64_t range, as that of Integer#chr.
    assert_raise_with_message(IndexError, "bit offset out of string") { S("\x00").bit_flip(-(2**100)) }
    assert_raise_with_message(ArgumentError, "bit offset out of representable range") { S("\x00").bit_get(2**100) }
    assert_raise_with_message(ArgumentError, "negative bit length") { S("\x00").bit_set(0, -(2**100)) }
    assert_raise_with_message(ArgumentError, "bit length out of representable range") { S("\x00").bit_set(0, 2**100) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_set(..-(2**100)) }
    assert_raise_with_message(ArgumentError, "bit range out of representable range") { S("\x00").bit_set(0..2**100) }
    assert_raise_with_message(ArgumentError, "expected 0 or 1 as bit") { S("\x00").bit_index(2**100) }

    # A message shows a Range only when each endpoint is nil or an Integer in the uint64_t range.
    assert_raise_with_message(IndexError, "bit range 9..#{2**64 - 1} out of string") { S("\x00").bit_set(9..2**64 - 1) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_set(-1..2**100) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_set(-1..2**64) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_count(-1..-(2**100)) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_set(4.0..11) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_put(4..Rational(2**100, 2**96), 0) }
    assert_raise_with_message(IndexError, "bit range out of string") { S("\x00").bit_get(-1.0..3) }

    # The bit argument of bit_index follows the message of lsb_first.
    assert_raise_with_message(ArgumentError, "expected 0 or 1 as bit: 2") { S("\x00").bit_index(2) }
    assert_raise_with_message(ArgumentError, "expected 0 or 1 as bit: -1") { S("\x00").bit_index(-1) }
  end

  def test_bit_count
    assert_equal(0, S("").bit_count)
    assert_equal(0, S("\x00").bit_count)
    assert_equal(8, S("\xFF").bit_count)
    assert_equal(8, S("\xAA\xF0").bit_count)
    # A full-string popcount is bit-order independent; the keyword is
    # validated but has no effect.
    assert_equal(8, S("\xFF").bit_count(lsb_first: false))
    assert_raise(ArgumentError) { S("\x00").bit_count(0) }
    assert_raise(ArgumentError) { S("\x00").bit_count(lsb_first: nil) }
  end

  def test_bit_count_region
    data = S("\xFF\x00\xF0")
    assert_equal(8, data.bit_count(0, 8))
    assert_equal(0, data.bit_count(8, 8))
    assert_equal(0, data.bit_count(16, 4))
    assert_equal(4, data.bit_count(20, 4))
    assert_equal(4, data.bit_count(4, 8))
    assert_equal(8, data.bit_count(0..7))
    assert_equal(0, data.bit_count(8..15))
    assert_equal(8, data.bit_count(0...8))
    assert_equal(4, data.bit_count(16..))
    assert_equal(8, data.bit_count(..7))
    assert_equal(12, data.bit_count(nil..nil))
    assert_equal(0, data.bit_count(0, 0))
    assert_equal(0, data.bit_count(0...0))

    # Reads clamp: only the part of the region that exists is counted.
    assert_equal(4, data.bit_count(16, 100))
    assert_equal(0, data.bit_count(24, 8))
    assert_equal(0, data.bit_count(100, 8))
    assert_equal(4, data.bit_count(16..100))
    assert_equal(0, data.bit_count(100..200))
    assert_equal(0, data.bit_count(2**62, 8))

    # lsb_first: selects which physical bits a non-byte-aligned region means.
    assert_equal(0, S("\xF0").bit_count(0, 4))
    assert_equal(4, S("\xF0").bit_count(0, 4, lsb_first: false))
    assert_equal(4, S("\xF0").bit_count(0..3, lsb_first: false))
    assert_equal(4, S("\xF0").bit_count(4, 4))

    assert_raise(IndexError) { S("\x00").bit_count(-1, 4) }
    assert_raise(IndexError) { S("\x00").bit_count(-1..3) }
    assert_raise(IndexError) { S("\x00").bit_count(..-1) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0, -1) }
    assert_raise(ArgumentError) { S("\x00").bit_count(2**100, 1) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0, 2**100) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0..2**100) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0..3, 4) }
    assert_raise_with_message(ArgumentError, "no bit length given") { S("\x00").bit_count(0) }
    # An explicit nil is an argument, not an omitted one.
    assert_raise(ArgumentError) { S("\x00").bit_count(nil) }
    assert_raise(TypeError) { S("\x00").bit_count(nil, 3) }
    assert_raise(TypeError) { S("\x00").bit_count(0, nil) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0..3, nil) }
    assert_raise(ArgumentError) { S("\x00").bit_count(0, 4, lsb_first: nil) }
  end

  def test_bit_get_region
    data = S("\xF0\xAA")
    assert_equal(0, data.bit_get(0))
    assert_equal(1, data.bit_get(4))
    assert_equal(0xF0, data.bit_get(0, 8))
    assert_equal(0xAA, data.bit_get(8, 8))
    assert_equal(0x0, data.bit_get(0, 4))
    assert_equal(0xF, data.bit_get(4, 4))
    assert_equal(0xAF, data.bit_get(4, 8))
    assert_equal(0xAAF0, data.bit_get(0, 16))
    assert_equal(0xF0, data.bit_get(0..7))
    assert_equal(0xAA, data.bit_get(8..))
    assert_equal(0xAAF0, data.bit_get(nil..nil))

    # MSB-first numbering: the first bit of the region is the MSB of the result.
    hdr = S("\x12\x34\x81\x80")
    assert_equal(0x1234, hdr.bit_get(0, 16, lsb_first: false))
    assert_equal(0x3412, hdr.bit_get(0, 16))
    assert_equal(0x234, hdr.bit_get(4, 12, lsb_first: false))
    assert_equal(1, hdr.bit_get(16, 1, lsb_first: false))

    # Wider than 64 bits.
    wide = S("\x01" + "\x00" * 9 + "\x80")
    assert_equal(1 | (1 << 87), wide.bit_get(0, 88))
    assert_equal((1 << 80) | (1 << 7), wide.bit_get(0, 88, lsb_first: false))
    ones = S("\xFF" * 16)
    assert_equal((1 << 64) - 1, ones.bit_get(5, 64))
    assert_equal((1 << 65) - 1, ones.bit_get(5, 65))

    # Regions do not clamp: a region that does not fit reads as nil.
    assert_nil(data.bit_get(8, 9))
    assert_nil(data.bit_get(8..16))
    assert_nil(data.bit_get(16, 1))
    assert_nil(data.bit_get(17, 0))
    assert_equal(0, data.bit_get(16, 0))
    assert_equal(0, data.bit_get(5..2))
    assert_equal(0, S("").bit_get(0, 0))
    assert_nil(S("").bit_get(0, 1))

    assert_raise(IndexError) { data.bit_get(-1, 4) }
    assert_raise(ArgumentError) { data.bit_get(0, -1) }
    assert_raise(ArgumentError) { data.bit_get(0..3, 4) }
    assert_raise(ArgumentError) { data.bit_get(0, 4, 1) }
    assert_raise(TypeError) { data.bit_get(0, nil) }
    assert_raise(ArgumentError) { data.bit_get(0, 4, lsb_first: nil) }

    # A negative Range endpoint does not count from the end.
    assert_raise(IndexError) { data.bit_get(-1..3) }
    assert_raise(IndexError) { data.bit_get(0..-1) }
    assert_raise(IndexError) { data.bit_get(..-1) }

    # A position or a length beyond 2**64 - 1 is not representable.  One
    # within that limit is only beyond the end.
    assert_raise(ArgumentError) { data.bit_get(2**64, 1) }
    assert_raise(ArgumentError) { data.bit_get(0, 2**64) }
    assert_raise(ArgumentError) { data.bit_get(2**64..) }
    assert_raise(ArgumentError) { data.bit_get(0..2**64) }
    assert_nil(data.bit_get(2**64 - 1, 1))
    assert_nil(data.bit_get(0, 2**64 - 1))
    assert_nil(data.bit_get(0..2**64 - 1))
    assert_nil(data.bit_get(2**63, 0))

    # A frozen receiver works, and the encoding has no effect.
    assert_equal(0xAF, S("\xF0\xAA").freeze.bit_get(4, 8))
    assert_equal(0xAF, S("\xF0\xAA").force_encoding(Encoding::UTF_16LE).bit_get(4, 8))
    utf8 = S("\xE3\x81\x82").force_encoding(Encoding::UTF_8)
    assert_equal(0x8281E3, utf8.bit_get(0, 24))
    assert_equal(0xE38182, utf8.bit_get(0, 24, lsb_first: false))

    fold = ->(str, off, len, order) do
      expected = 0
      len.times do |i|
        bit = str.bit_get(off + i, lsb_first: order)
        expected |= bit << (order ? i : len - 1 - i)
      end
      expected
    end

    # Agrees with the one-bit form at every offset and length.  The string
    # is longer than 64 bits, so that both the word path and the buffer path
    # see regions that are not byte-aligned.
    s = S("\x5A\xC3\x3C\x01\x80\xFE\x7F\x96\x69\x0F\xF0\xA5")
    [true, false].each do |order|
      (0..96).each do |off|
        (0..(96 - off)).each do |len|
          assert_equal(fold.(s, off, len, order), s.bit_get(off, len, lsb_first: order), "off=#{off} len=#{len} lsb_first=#{order}")
        end
      end
    end

    # A region wider than 1024 bytes takes its buffer from the heap.
    big = S("\x5A\xC3\x3C" * 400)
    [true, false].each do |order|
      assert_equal(fold.(big, 3, 9000, order), big.bit_get(3, 9000, lsb_first: order), "lsb_first=#{order}")
    end
  end

  def test_bit_index
    data = S("\xF0")
    assert_equal(4, data.bit_index(1))
    assert_equal(0, data.bit_index(0))
    assert_nil(S("\x00").bit_index(1))
    assert_nil(S("\xFF").bit_index(0))
    assert_nil(S("").bit_index(1))
    assert_equal(4, data.dup.freeze.bit_index(1))

    # offset: the search begins there, the result stays absolute.
    assert_equal(5, data.bit_index(1, 5))
    assert_nil(data.bit_index(0, 4))
    assert_nil(data.bit_index(1, 8))

    # A window clamps to the end of self; an empty window is nil.
    assert_equal(4, data.bit_index(1, 0..4))
    assert_nil(data.bit_index(1, 0...4))
    assert_equal(4, data.bit_index(1, 4..4))
    assert_nil(data.bit_index(1, 4...4))
    assert_nil(data.bit_index(1, 5..4))
    assert_equal(7, data.bit_index(1, 7..100))
    assert_nil(data.bit_index(1, 8..100))
    assert_equal(4, data.bit_index(1, 0, 5))
    assert_nil(data.bit_index(1, 0, 4))
    assert_nil(data.bit_index(1, 4, 0))
    assert_equal(7, data.bit_index(1, 7, 100))
    assert_nil(data.bit_index(1, 8, 100))
    assert_equal(1, S("\xFD\x03").bit_index(0, 1...10))
    assert_nil(S("\xFD\x03").bit_index(0, 2...10))
    assert_equal(10, S("\xFD\x03").bit_index(0, 2..))

    # Bytes with no matching bit are skipped.
    sparse = S("\x00" * 100 + "\x40" + "\x00" * 100)
    assert_equal(806, sparse.bit_index(1))
    assert_equal(806, sparse.bit_index(1, 806))
    assert_nil(sparse.bit_index(1, 807))
    assert_equal(801, sparse.bit_index(1, lsb_first: false))
    dense = S("\xFF" * 100 + "\xBF" + "\xFF" * 100)
    assert_equal(806, dense.bit_index(0))
    assert_equal(801, dense.bit_index(0, lsb_first: false))

    # lsb_first: false numbers the bits within each byte from the MSB.
    assert_equal(0, data.bit_index(1, lsb_first: false))
    assert_equal(4, data.bit_index(0, lsb_first: false))
    assert_nil(data.bit_index(0, 0...4, lsb_first: false))
    assert_equal(4, data.bit_index(0, 0..4, lsb_first: false))

    # The encoding has no effect.
    utf8 = S("\xE3\x81\x82").force_encoding(Encoding::UTF_8)
    assert_equal(2, utf8.bit_index(0))
    assert_equal(3, utf8.bit_index(0, lsb_first: false))
    assert_equal(4, S("\xF0\xAA").force_encoding(Encoding::UTF_16LE).bit_index(1))

    # A negative Range endpoint does not count from the end.
    assert_raise(IndexError) { data.bit_index(1, -1..3) }
    assert_raise(IndexError) { data.bit_index(1, 0..-1) }
    assert_raise(IndexError) { data.bit_index(1, ..-1) }

    # A position or a length beyond 2**64 - 1 is not representable.  One
    # within that limit is only beyond the end, and a window clamps.
    assert_raise(ArgumentError) { data.bit_index(1, 2**64) }
    assert_raise(ArgumentError) { data.bit_index(1, 0, 2**64) }
    assert_raise(ArgumentError) { data.bit_index(1, 2**64..) }
    assert_raise(ArgumentError) { data.bit_index(1, 0..2**64) }
    assert_nil(data.bit_index(1, 2**64 - 1))
    assert_nil(data.bit_index(1, 2**63, 0))
    assert_equal(4, data.bit_index(1, 0, 2**64 - 1))
    assert_equal(4, data.bit_index(1, 0..2**64 - 1))

    # Agrees with a scan of the one-bit form of bit_get at every window, for
    # both bits and both orders.  The string has a byte of only 0 bits and a
    # byte of only 1 bits, so that the search skips a byte for either bit.
    s = S("\x5A\x00\xFF\x3C")
    [true, false].each do |order|
      [0, 1].each do |bit|
        (0..32).each do |off|
          scan = ->(len) { (off...(off + len)).find { |i| s.bit_get(i, lsb_first: order) == bit } }
          msg = "bit=#{bit} off=#{off} lsb_first=#{order}"
          assert_equal(scan.(32 - off), s.bit_index(bit, off, lsb_first: order), msg)
          (0..(32 - off)).each do |len|
            msg = "bit=#{bit} off=#{off} len=#{len} lsb_first=#{order}"
            assert_equal(scan.(len), s.bit_index(bit, off, len, lsb_first: order), msg)
            assert_equal(scan.(len), s.bit_index(bit, off...(off + len), lsb_first: order), msg)
          end
        end
      end
    end

    # The search skips the words that hold no matching bit.  Compare it with
    # a search of the unpacked bit string on windows that cross the word
    # boundaries.
    [
      S("\x00" * 40), S("\xFF" * 40),
      S("\x00" * 17 + "\x08" + "\x00" * 22), S("\xFF" * 23 + "\xEF" + "\xFF" * 16),
      S("\x00" * 39 + "\x80"), S("\x01" + "\x00" * 39),
    ].each do |s|
      [true, false].each do |order|
        unpacked = s.unpack1(order ? "b*" : "B*")
        [0, 1].each do |bit|
          (0..320).each do |off|
            msg = "s=#{s.b.inspect} bit=#{bit} off=#{off} lsb_first=#{order}"
            assert_equal(unpacked.index(bit.to_s, off), s.bit_index(bit, off, lsb_first: order), msg)
            [1, 63, 64, 65, 129, 320 - off].each do |len|
              next if off + len > 320
              expected = unpacked[off, len].index(bit.to_s)
              expected += off if expected
              assert_equal(expected, s.bit_index(bit, off, len, lsb_first: order), "#{msg} len=#{len}")
            end
          end
        end
      end
    end

    assert_raise(ArgumentError) { data.bit_index(2) }
    assert_raise(ArgumentError) { data.bit_index(-1) }
    assert_raise(TypeError) { data.bit_index(nil) }
    assert_raise(TypeError) { data.bit_index("1") }
    # true and false are not bit values.
    assert_raise(TypeError) { data.bit_index(true) }
    assert_raise(TypeError) { data.bit_index(false) }
    assert_raise(TypeError) { data.bit_index(true, 0, 4) }
    assert_raise(IndexError) { data.bit_index(1, -1) }
    assert_raise(ArgumentError) { data.bit_index(1, 0, -1) }
    assert_raise(ArgumentError) { data.bit_index(1, 0..4, 1) }
    assert_raise(ArgumentError) { data.bit_index }
    assert_raise(ArgumentError) { data.bit_index(1, 0, 0, 0) }
    assert_raise(ArgumentError) { data.bit_index(1, lsb_first: nil) }
  end

  def test_bit_region_argument_side_effect
    # Coercing an argument (Integer#to_int, or a Range endpoint) may run user
    # code that resizes the receiver.  The bounds check and the memory access
    # must both see the post-coercion length, or a stale size lets the region
    # method read or write out of bounds.
    shrink = Class.new do
      def initialize(str, value); @str, @value = str, value; end
      def to_int; @str.replace("\xFF".b); @value; end
    end

    # Writes: the region no longer fits the shrunken string, so this must raise
    # rather than write past the reallocated buffer.
    s = S("\x00") * 8
    assert_raise(IndexError) { s.bit_set(0, shrink.new(s, 64)) }
    assert_equal("\xFF".b, s.b)

    # A Range endpoint is coerced the same way; a beginless range keeps the
    # custom object out of Range's begin <=> end construction check.
    s = S("\x00") * 8
    assert_raise(IndexError) { s.bit_set(..shrink.new(s, 63)) }
    assert_equal("\xFF".b, s.b)

    # Reads clamp to the post-coercion length instead of reading freed memory.
    s = S("\xFF") * 8
    assert_equal(8, s.bit_count(0, shrink.new(s, 64)))
    assert_equal("\xFF".b, s.b)

    # A bit_get region sees that it no longer fits and returns nil instead of
    # reading past the end.
    s = S("\xFF") * 8
    assert_nil(s.bit_get(0, shrink.new(s, 64)))
    assert_equal("\xFF".b, s.b)

    # bit_put coerces the offset, the length and the value before it reads
    # the length of the receiver.
    s = S("\x00") * 8
    assert_raise(IndexError) { s.bit_put(8, 8, shrink.new(s, 1)) }
    assert_equal("\xFF".b, s.b)
    s = S("\x00") * 8
    assert_raise(IndexError) { s.bit_put(0, shrink.new(s, 64), 1) }
    assert_equal("\xFF".b, s.b)
    s = S("\x00") * 8
    assert_raise(IndexError) { s.bit_put(..shrink.new(s, 63), 1) }
    assert_equal("\xFF".b, s.b)

    # bit_index searches the post-coercion string.
    s = S("\x00") * 8
    assert_nil(s.bit_index(0, shrink.new(s, 1)))
    assert_equal("\xFF".b, s.b)
    # The bit, the length and a Range endpoint are coerced before the search
    # too, so the window clamps to the shrunken string.
    s = S("\x00") * 8
    assert_nil(s.bit_index(shrink.new(s, 0)))
    assert_equal("\xFF".b, s.b)
    s = S("\x00") * 8
    assert_nil(s.bit_index(0, 0, shrink.new(s, 64)))
    assert_equal("\xFF".b, s.b)
    s = S("\x00") * 8
    assert_nil(s.bit_index(0, ..shrink.new(s, 63)))
    assert_equal("\xFF".b, s.b)
  end

  def test_bit_put
    s = S("\x00")
    assert_same(s, s.bit_put(1, 1))
    assert_equal(S("\x02"), s)
    s.bit_put(1, 0)
    assert_equal(S("\x00"), s)
    s.bit_put(1, 1, lsb_first: false)
    assert_equal(S("\x40"), s)
    s = S("\x00\x00")
    s.bit_put(8, 1, lsb_first: false)
    assert_equal(S("\x00\x80"), s)

    # The one-bit form accepts only 0 and 1, and does not change self otherwise.
    s = S("\x00")
    assert_raise(RangeError) { s.bit_put(0, 2) }
    assert_raise(RangeError) { s.bit_put(0, -1) }
    assert_raise(RangeError) { s.bit_put(0, 0x80) }
    assert_raise(RangeError) { s.bit_put(0, 2**100) }
    assert_raise(TypeError) { s.bit_put(0, true) }
    assert_raise(TypeError) { s.bit_put(0, nil) }
    assert_equal(S("\x00"), s)

    assert_raise(IndexError) { S("\x00").bit_put(8, 1) }
    assert_raise(IndexError) { S("\x00").bit_put(-1, 1) }
    assert_raise(IndexError) { S("").bit_put(0, 0) }
    assert_raise(ArgumentError) { S("\x00").bit_put(2**100, 1) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0, 1, 1, 1) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0, 1, lsb_first: nil) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_put(0, 1) }

    shared = S("fooXbar").split(S("X")).last
    shared.bit_put(0, 1)
    assert_equal(S("car").b, shared.b)
  end

  def test_bit_put_region
    data = S("\x00\x00")
    assert_same(data, data.bit_put(4, 8, 0xAF))
    assert_equal(S("\xF0\x0A"), data)
    assert_equal(0xAF, data.bit_get(4, 8))
    data = S("\x00\x00")
    data.bit_put(4..11, 0xAF)
    assert_equal(S("\xF0\x0A"), data)
    data = S("\x00\x00")
    data.bit_put(8.., 0xAA)
    assert_equal(S("\x00\xAA"), data)
    data.bit_put(...4, 0xF)
    assert_equal(S("\x0F\xAA"), data)
    data.bit_put(nil..nil, 0x1234)
    assert_equal(S("\x34\x12"), data)

    # The bits outside the region do not change.
    data = S("\xFF\xFF")
    data.bit_put(4, 8, 0)
    assert_equal(S("\x0F\xF0"), data)
    data = S("\xFF")
    data.bit_put(3, 2, 0b01)
    assert_equal(S("\xEF"), data)
    data = S("\xFF")
    data.bit_put(3, 2, 0b01, lsb_first: false)
    assert_equal(S("\xEF"), data)

    # MSB-first numbering: the first bit of the region takes the MSB of the value.
    hdr = S("\x00\x00\x00\x00")
    hdr.bit_put(0, 16, 0x1234, lsb_first: false)
    assert_equal(S("\x12\x34\x00\x00"), hdr)
    hdr.bit_put(16, 16, 0x8180, lsb_first: false)
    assert_equal(S("\x12\x34\x81\x80"), hdr)
    hdr.bit_put(4, 12, 0xABC, lsb_first: false)
    assert_equal(S("\x1A\xBC\x81\x80"), hdr)
    hdr.bit_put(0, 16, 0x3412)
    assert_equal(S("\x12\x34\x81\x80"), hdr)

    # Wider than 64 bits.
    wide = S("\x00" * 11)
    wide.bit_put(0, 88, 1 | (1 << 87))
    assert_equal(S("\x01" + "\x00" * 9 + "\x80"), wide)
    wide = S("\x00" * 11)
    wide.bit_put(0, 88, (1 << 80) | (1 << 7), lsb_first: false)
    assert_equal(S("\x01" + "\x00" * 9 + "\x80"), wide)
    zeros = S("\x00" * 16)
    zeros.bit_put(5, 64, (1 << 64) - 1)
    assert_equal((1 << 64) - 1, zeros.bit_get(5, 64))
    assert_equal(64, zeros.bit_count)
    zeros = S("\x00" * 16)
    zeros.bit_put(5, 65, (1 << 65) - 1)
    assert_equal((1 << 65) - 1, zeros.bit_get(5, 65))
    assert_equal(65, zeros.bit_count)

    # The value must fit in the region: no truncation, and self is unchanged.
    data = S("\x00\x00")
    assert_raise(RangeError) { data.bit_put(0, 4, 0x10) }
    assert_raise(RangeError) { data.bit_put(0, 4, 0x1F) }
    assert_raise(RangeError) { data.bit_put(0, 8, 0x100) }
    assert_raise(RangeError) { data.bit_put(4, 8, 0x100) }
    assert_raise(RangeError) { data.bit_put(0, 16, 0x10000) }
    assert_raise(RangeError) { data.bit_put(0.., 0x10000) }
    assert_raise(RangeError) { data.bit_put(0, 16, 2**100) }
    assert_raise(RangeError) { data.bit_put(0, 4, 0x10, lsb_first: false) }
    assert_raise(RangeError) { data.bit_put(0, 4, -1) }
    assert_raise(RangeError) { data.bit_put(0, 16, -1) }
    assert_raise(RangeError) { data.bit_put(0, 16, -(2**100)) }
    assert_equal(S("\x00\x00"), data)
    assert_raise_with_message(RangeError, "31 out of 4-bit range") { data.bit_put(0, 4, 0x1F) }
    assert_raise_with_message(RangeError, "-1 out of 4-bit range") { data.bit_put(0, 4, -1) }
    # The message does not expand a Bignum, as that of Integer#chr.
    assert_raise_with_message(RangeError, "bignum out of 16-bit range") { data.bit_put(0, 16, 2**100) }
    assert_raise_with_message(RangeError, "bignum out of 16-bit range") { data.bit_put(0, 16, -(2**100)) }
    wide = S("\x00" * 16)
    assert_raise(RangeError) { wide.bit_put(5, 65, 1 << 65) }
    assert_raise(RangeError) { wide.bit_put(0, 65, 1 << 72) }
    assert_raise(RangeError) { wide.bit_put(0, 65, -1) }
    assert_equal(S("\x00" * 16), wide)
    data.bit_put(0, 4, 0xF)
    data.bit_put(0, 16, 0xFFFF)
    assert_equal(S("\xFF\xFF"), data)

    # A masked value writes the low bits, or a negative value as two's complement.
    data = S("\x00")
    data.bit_put(0, 4, 0x1F & 0xF)
    data.bit_put(4, 4, -2 & 0xF)
    assert_equal(S("\xEF"), data)

    # A Float value is converted with to_int, as the offset and the length
    # are.  The fit check applies to the converted Integer.
    data = S("\x00")
    data.bit_put(0, 4, 3.7)
    assert_equal(S("\x03"), data)
    data.bit_put(0, 4, 15.9)
    assert_equal(S("\x0F"), data)
    assert_raise(RangeError) { data.bit_put(0, 4, 16.5) }
    assert_raise(RangeError) { data.bit_put(0, 4, -1.5) }
    assert_equal(S("\x0F"), data)

    # An empty region accepts only 0 and writes nothing.
    data = S("\xA5")
    assert_same(data, data.bit_put(0, 0, 0))
    data.bit_put(8, 0, 0)
    data.bit_put(5..2, 0)
    data.bit_put(8.., 0)
    assert_equal(S("\xA5"), data)
    assert_raise(RangeError) { data.bit_put(0, 0, 1) }
    assert_raise(RangeError) { data.bit_put(0, 0, -1) }

    # Regions do not clamp, and self is never extended.
    assert_raise(IndexError) { S("\x00").bit_put(0, 9, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(8, 1, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(0..8, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(9, 0, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(9.., 0) }
    assert_raise(IndexError) { S("").bit_put(0..7, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(-1, 4, 0) }
    assert_raise(IndexError) { S("\x00").bit_put(-1..2, 0) }
    # A position error is reported before a value error.
    assert_raise(IndexError) { S("\x00").bit_put(4, 8, 0x1FF) }

    assert_raise(ArgumentError) { S("\x00").bit_put(0, -1, 0) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0, 2**100, 0) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0..3, 4, 0) }
    assert_raise(TypeError) { S("\x00").bit_put(0, nil, 0) }
    assert_raise(TypeError) { S("\x00").bit_put(0, 4, nil) }
    assert_raise(TypeError) { S("\x00").bit_put(0..3, nil) }
    assert_raise(ArgumentError) { S("\x00").bit_put(0, 4, 0, lsb_first: nil) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_put(0..3, 0) }
    assert_raise(FrozenError) { S("\x00").freeze.bit_put(0, 0, 0) }

    # Copy-on-write: mutating must not affect a shared sibling.
    shared = S("fooXbar").split(S("X")).last
    shared.bit_put(0..7, 0xFF)
    assert_equal(S("\xFFar").b, shared.b)

    # Round trip with bit_get at every offset and length, and no change
    # outside the region.
    [true, false].each do |order|
      [S("\x00\x00\x00"), S("\xFF\xFF\xFF"), S("\x5A\xC3\x3C")].each do |base|
        (0..23).each do |off|
          (0..(24 - off)).each do |len|
            [0, (1 << len) - 1, 0xA5C33C & ((1 << len) - 1)].each do |value|
              s = base.dup
              s.bit_put(off, len, value, lsb_first: order)
              msg = "base=#{base.b.inspect} value=#{value} off=#{off} len=#{len} lsb_first=#{order}"
              assert_equal(value, s.bit_get(off, len, lsb_first: order), msg)
              assert_equal(base.bit_get(0, off, lsb_first: order), s.bit_get(0, off, lsb_first: order), msg)
              assert_equal(base.bit_get(off + len.., lsb_first: order), s.bit_get(off + len.., lsb_first: order), msg)
            end
          end
        end
      end
    end

    # The same round trip on a string longer than 64 bits, so that regions
    # wider than 64 bits are not byte-aligned.
    base = S("\x5A\xC3\x3C\x01\x80\xFE\x7F\x96\x69\x0F\xF0\xA5")
    pattern = 0xA5C33C5A0FF096697F01FE80
    [true, false].each do |order|
      (0..96).each do |off|
        (0..(96 - off)).each do |len|
          [(1 << len) - 1, pattern & ((1 << len) - 1)].each do |value|
            s = base.dup
            s.bit_put(off, len, value, lsb_first: order)
            msg = "value=#{value} off=#{off} len=#{len} lsb_first=#{order}"
            assert_equal(value, s.bit_get(off, len, lsb_first: order), msg)
            assert_equal(base.bit_get(0, off, lsb_first: order), s.bit_get(0, off, lsb_first: order), msg)
            assert_equal(base.bit_get(off + len.., lsb_first: order), s.bit_get(off + len.., lsb_first: order), msg)
          end
        end
      end
    end

    # A region wider than 1024 bytes takes the buffer of the value from the heap.
    value = (3**5678) & ((1 << 9000) - 1)
    [true, false].each do |order|
      big = S("\x00" * 1200)
      big.bit_put(3, 9000, value, lsb_first: order)
      assert_equal(value, big.bit_get(3, 9000, lsb_first: order), "lsb_first=#{order}")
      assert_equal(0, big.bit_get(0, 3, lsb_first: order), "lsb_first=#{order}")
      assert_equal(0, big.bit_get(9003.., lsb_first: order), "lsb_first=#{order}")
      assert_raise(RangeError) { big.bit_put(3, 9000, 1 << 9000, lsb_first: order) }
      assert_equal(value, big.bit_get(3, 9000, lsb_first: order), "lsb_first=#{order}")
    end
  end

  def test_bit_put_encoding
    # The encoding has no effect, and a write clears the cached code range.
    s = S("a").force_encoding(Encoding::UTF_8)
    assert_predicate(s, :ascii_only?)
    s.bit_put(7, 1)
    assert_equal("\xE1".b, s.b)
    assert_equal(Encoding::UTF_8, s.encoding)
    assert_not_predicate(s, :ascii_only?)
    assert_not_predicate(s, :valid_encoding?)
    s.bit_put(0, 8, 0x62)
    assert_equal("b".b, s.b)
    assert_predicate(s, :ascii_only?)
    assert_predicate(s, :valid_encoding?)

    s = S("\x00\x00").force_encoding(Encoding::UTF_16LE)
    s.bit_put(4, 8, 0xAF)
    assert_equal("\xF0\x0A".b, s.b)
    assert_equal(Encoding::UTF_16LE, s.encoding)
  end

  def test_bit_put_chilled_string_warning
    return unless @cls == String
    assert_bit_op_chilled_string_warning(:bit_put, 7000 * 8, 1)
    assert_bit_op_chilled_string_warning(:bit_put, 7000 * 8, 2, 1)
    assert_bit_op_chilled_string_warning(:bit_put, (7000 * 8)..(7100 * 8), 1)
  end

  def test_bitwise
    s = S("\x00\xAA")
    result = s.bitwise_not
    assert_equal(S("\xFF\x55").b, result)
    assert_not_same(s, result)
    assert_equal(S("\x00\xAA"), s)
    assert_equal(Encoding::BINARY, result.encoding)

    assert_same(s, s.bitwise_not!)
    assert_equal(S("\xFF\x55"), s)

    assert_equal(S("\xC0").b, S("\xF0").bitwise_and(S("\xCC")))
    assert_equal(S("\xFC").b, S("\xF0").bitwise_or(S("\x0C")))
    assert_equal(S("\x3C").b, S("\xF0").bitwise_xor(S("\xCC")))
    assert_equal(Encoding::BINARY, S("\xF0").force_encoding("UTF-8").bitwise_and(S("\xCC")).encoding)
    assert_equal(Encoding::BINARY, S("\xF0").force_encoding("UTF-8").bitwise_or(S("\x0C")).encoding)
    assert_equal(Encoding::BINARY, S("\xF0").force_encoding("UTF-8").bitwise_xor(S("\xCC")).encoding)

    s = S("\xF0")
    assert_same(s, s.bitwise_and!(S("\xCC")))
    assert_equal(S("\xC0"), s)
    assert_same(s, s.bitwise_or!(S("\x0C")))
    assert_equal(S("\xCC"), s)
    assert_same(s, s.bitwise_xor!(S("\xFF")))
    assert_equal(S("\x33"), s)

    other = Object.new
    def other.to_str
      "\xCC"
    end
    assert_equal(S("\xC0").b, S("\xF0").bitwise_and(other))

    assert_raise(ArgumentError) { S("\x00").bitwise_and(S("\x00\x00")) }
    assert_raise(TypeError) { S("\x00").bitwise_or(Object.new) }
    assert_raise(FrozenError) { S("\x00").freeze.bitwise_not! }
    assert_raise(FrozenError) { S("\x00").freeze.bitwise_xor!(S("\x00")) }

    n = 4_194_304
    all_assertions_foreach(%w[and or xor]) do |op|
      other = "C" * n
      target = eval("'#{'A' * n}'") # chilled string literal, size n
      EnvUtil.with_chilled_string_warning(proc {other.clear}) do
        assert_raise(ArgumentError) {target.__send__("bitwise_#{op}!", other)}
      end
    end
  end

  def test_each_codepoint
    # Single byte optimization
    assert_equal 65, S("ABC").each_codepoint.next

    s = S("\u3042\u3044\u3046")

    res = []
    assert_equal s.object_id, s.each_codepoint {|x| res << x }.object_id
    assert_equal(0x3042, res[0])
    assert_equal(0x3044, res[1])
    assert_equal(0x3046, res[2])

    assert_equal 0x3042, s.each_codepoint.next
  end

  def test_codepoints
    # Single byte optimization
    assert_equal [65, 66, 67], S("ABC").codepoints

    s = S("\u3042\u3044\u3046")
    assert_equal [0x3042, 0x3044, 0x3046], s.codepoints

    res = []
    assert_equal s.object_id, s.codepoints {|x| res << x }.object_id
    assert_equal(0x3042, res[0])
    assert_equal(0x3044, res[1])
    assert_equal(0x3046, res[2])
    s = S("ABC")
    res = []
    assert_same s, s.codepoints {|x| res << x }
    assert_equal [65, 66, 67], res
  end

  def test_each_char
    s = S("ABC")

    res = []
    assert_equal s.object_id, s.each_char {|x| res << x }.object_id
    assert_equal("A", res[0])
    assert_equal("B", res[1])
    assert_equal("C", res[2])

    assert_equal "A", S("ABC").each_char.next
  end

  def test_chars
    s = S("ABC")
    assert_equal ["A", "B", "C"], s.chars

    res = []
    assert_equal s.object_id, s.chars {|x| res << x }.object_id
    assert_equal("A", res[0])
    assert_equal("B", res[1])
    assert_equal("C", res[2])
  end

  def test_each_grapheme_cluster
    [
      "\u{0D 0A}",
      "\u{20 200d}",
      "\u{600 600}",
      "\u{600 20}",
      "\u{261d 1F3FB}",
      "\u{1f600}",
      "\u{20 308}",
      "\u{1F477 1F3FF 200D 2640 FE0F}",
      "\u{1F468 200D 1F393}",
      "\u{1F46F 200D 2642 FE0F}",
      "\u{1f469 200d 2764 fe0f 200d 1f469}",
    ].each do |g|
      assert_equal [g], g.each_grapheme_cluster.to_a
      assert_equal 1, g.each_grapheme_cluster.size
    end

    [
      ["\u{a 324}", ["\u000A", "\u0324"]],
      ["\u{d 324}", ["\u000D", "\u0324"]],
      ["abc", ["a", "b", "c"]],
    ].each do |str, grapheme_clusters|
      assert_equal grapheme_clusters, str.each_grapheme_cluster.to_a
      assert_equal grapheme_clusters.size, str.each_grapheme_cluster.size
    end

    s = ("x"+"\u{10ABCD}"*250000)
    assert_empty(s.each_grapheme_cluster {s.clear})
  end

  def test_grapheme_clusters
    [
      "\u{20 200d}",
      "\u{600 600}",
      "\u{600 20}",
      "\u{261d 1F3FB}",
      "\u{1f600}",
      "\u{20 308}",
      "\u{1F477 1F3FF 200D 2640 FE0F}",
      "\u{1F468 200D 1F393}",
      "\u{1F46F 200D 2642 FE0F}",
      "\u{1f469 200d 2764 fe0f 200d 1f469}",
    ].product([Encoding::UTF_8, *WIDE_ENCODINGS]) do |g, enc|
      g = g.encode(enc)
      assert_equal [g], g.grapheme_clusters
    end

    [
      "\u{a 324}",
      "\u{d 324}",
      "abc",
    ].product([Encoding::UTF_8, *WIDE_ENCODINGS]) do |g, enc|
      g = g.encode(enc)
      assert_equal g.chars, g.grapheme_clusters
    end
    assert_equal ["a", "b", "c"], S("abc").b.grapheme_clusters

    s = S("ABC").b
    res = []
    assert_same s, s.grapheme_clusters {|x| res << x }
    assert_equal(3, res.size)
    assert_equal("A", res[0])
    assert_equal("B", res[1])
    assert_equal("C", res[2])
  end

  def test_grapheme_clusters_memory_leak
    assert_no_memory_leak([], "", "#{<<~"begin;"}\n#{<<~'end;'}", "[Bug #todo]", rss: true)
    begin;
      str = "hello world".encode(Encoding::UTF_32LE)

      10_000.times do
        str.grapheme_clusters
      end
    end;
  end

  def test_each_grapheme_cluster_break_memory_leak
    assert_no_memory_leak([], "", "#{<<~"begin;"}\n#{<<~'end;'}", rss: true)
    begin;
      str = "hello world".encode(Encoding::UTF_32LE)

      10_000.times do
        str.each_grapheme_cluster { break }
      end
    end;
  end

  def test_grapheme_clusters_modified_in_match
    {"grapheme_clusters.size" => "grapheme_clusters", "each_grapheme_cluster.size" => "Enumerator#size"}.each do |call, frame|
      assert_separately([], "#{<<~"begin;"}\n#{<<~"end;"}")
      begin;
        cluster = "e" + "\u0301" * 2000 # many steps in one onig_match
        main = Thread.current
        t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        n = 100
        while true
          s = cluster * n
          done = false
          th = Thread.new do
            Thread.pass until (in_match = main.backtrace.any? { it.include?(#{frame.dump}) }) || done
            s.replace("x") if in_match
            in_match
          end
          result = s.#{call}
          done = true
          assert_equal(n, result)
          break if th.value
          if Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0 > 10
            omit "no thread switch in #{call}"
          end
          n *= 2
        end
      end;
    end
  end

  def test_byteslice_grapheme_clusters
    string = "안녕"
    assert_equal(["안"], string.byteslice(0,4).grapheme_clusters)
  end

  def test_each_line
    verbose, $VERBOSE = $VERBOSE, nil

    save = $/
    $/ = "\n"
    res=[]
    S("hello\nworld").each_line {|x| res << x}
    assert_equal(S("hello\n"), res[0])
    assert_equal(S("world"),   res[1])

    res=[]
    S("hello\n\n\nworld").each_line(S('')) {|x| res << x}
    assert_equal(S("hello\n\n"), res[0])
    assert_equal(S("world"),     res[1])

    res=[]
    S("hello\r\n\r\nworld").each_line(S('')) {|x| res << x}
    assert_equal(S("hello\r\n\r\n"), res[0])
    assert_equal(S("world"),         res[1])

    $/ = "!"

    res=[]
    S("hello!world").each_line {|x| res << x}
    assert_equal(S("hello!"), res[0])
    assert_equal(S("world"),  res[1])

    $/ = "ab"

    res=[]
    S("a").lines.each {|x| res << x}
    assert_equal(1, res.size)
    assert_equal(S("a"), res[0])

    $/ = save

    s = nil
    S("foo\nbar").each_line(nil) {|s2| s = s2 }
    assert_equal("foo\nbar", s)

    assert_equal "hello\n", S("hello\nworld").each_line.next
    assert_equal "hello\nworld", S("hello\nworld").each_line(nil).next

    bug7646 = "[ruby-dev:46827]"
    assert_nothing_raised(bug7646) do
      S("\n\u0100").each_line("\n") {}
    end
  ensure
    $/ = save
    $VERBOSE = verbose
  end

  def test_each_line_modified_separator
    sep = S("x" * 1_000_000)
    assert_raise_with_message(RuntimeError, /string modified/) do
      S("a#{sep}b#{sep}c").each_line(sep) do |x|
        sep.clear
      end
    end
  end

  def test_each_line_chomp
    res = []
    S("hello\nworld").each_line("\n", chomp: true) {|x| res << x}
    assert_equal(S("hello"), res[0])
    assert_equal(S("world"), res[1])

    res = []
    S("hello\n\n\nworld\n").each_line(S(''), chomp: true) {|x| res << x}
    assert_equal(S("hello"), res[0])
    assert_equal(S("world\n"), res[1])

    res = []
    S("hello\r\n\r\nworld\r\n").each_line(S(''), chomp: true) {|x| res << x}
    assert_equal(S("hello"), res[0])
    assert_equal(S("world\r\n"), res[1])

    res = []
    S("hello\r\n\n\nworld").each_line(S(''), chomp: true) {|x| res << x}
    assert_equal(S("hello"), res[0])
    assert_equal(S("world"), res[1])

    res = []
    S("hello!world").each_line(S('!'), chomp: true) {|x| res << x}
    assert_equal(S("hello"), res[0])
    assert_equal(S("world"), res[1])

    res = []
    S("a").each_line(S('ab'), chomp: true).each {|x| res << x}
    assert_equal(1, res.size)
    assert_equal(S("a"), res[0])

    s = nil
    S("foo\nbar").each_line(nil, chomp: true) {|s2| s = s2 }
    assert_equal("foo\nbar", s)

    assert_equal "hello", S("hello\nworld").each_line(chomp: true).next
    assert_equal "hello\nworld", S("hello\nworld").each_line(nil, chomp: true).next

    res = []
    S("").each_line(chomp: true) {|x| res << x}
    assert_equal([], res)

    res = []
    S("\n").each_line(chomp: true) {|x| res << x}
    assert_equal([S("")], res)

    res = []
    S("\r\n").each_line(chomp: true) {|x| res << x}
    assert_equal([S("")], res)

    res = []
    S("a\n b\n").each_line(" ", chomp: true) {|x| res << x}
    assert_equal([S("a\n"), S("b\n")], res)
  end

  def test_lines
    s = S("hello\nworld")
    assert_equal ["hello\n", "world"], s.lines
    assert_equal ["hello\nworld"], s.lines(nil)

    res = []
    assert_equal s.object_id, s.lines {|x| res << x }.object_id
    assert_equal(S("hello\n"), res[0])
    assert_equal(S("world"),  res[1])

    s = S("AB").force_encoding(Encoding::UTF_32LE)
    sep = S("B").force_encoding(Encoding::UTF_32LE)

    assert_equal([s], s.lines(sep))
    assert_equal([s], s.lines(sep, chomp: true))
  end

  def test_empty?
    assert_empty(S(""))
    assert_not_empty(S("not"))
  end

  def test_end_with?
    assert_send([S("hello"), :end_with?, S("llo")])
    assert_not_send([S("hello"), :end_with?, S("ll")])
    assert_send([S("hello"), :end_with?, S("el"), S("lo")])
    assert_send([S("hello"), :end_with?, S("")])
    assert_not_send([S("hello"), :end_with?])

    bug5536 = '[ruby-core:40623]'
    assert_raise(TypeError, bug5536) {S("str").end_with? :not_convertible_to_string}
  end

  def test_eql?
    a = S("hello")
    assert_operator(a, :eql?, S("hello"))
    assert_operator(a, :eql?, a)
  end

  def test_gsub_keep_in_lookbehind
    assert_equal("axxx", S("aaaa").gsub(/(?<=\Ka)a/, "x"))
    assert_equal("axxx", S("aaaa").gsub(/(?<=\Ka)a/) { "x" })
    assert_equal("axxx", S("aaaa").gsub(/(?<=\Ka)a/, "a" => "x"))
    assert_equal("aZZ", S("abc").gsub(/b|(?<=a\Kb)c/, "Z"))
    assert_equal("abXc", S("abc").gsub(/(?<=a\Kb)/, "X"))
    assert_equal(["ab", "c"], S("abc").split(/(?<=a\Kb)/))
    assert_equal([""], S("abc").scan(/(?<=a\Kb)/))
    assert_equal(2, S("aaaa").index(/(?<=\Ka)a/, 2))
  end

  def test_gsub
    assert_equal(S("h*ll*"),     S("hello").gsub(/[aeiou]/, S('*')))
    assert_equal(S("h<e>ll<o>"), S("hello").gsub(/([aeiou])/, S('<\1>')))
    assert_equal(S("h e l l o "),
                 S("hello").gsub(/./) { |s| s[0].to_s + S(' ')})
    assert_equal(S("HELL-o"),
                 S("hello").gsub(/(hell)(.)/) { |s| $1.upcase + S('-') + $2 })
    assert_equal(S("<>h<>e<>l<>l<>o<>"), S("hello").gsub(S(''), S('<\0>')))

    assert_equal("z", S("abc").gsub(/./, "a" => "z"), "moved from btest/knownbug")

    assert_raise(ArgumentError) { S("foo").gsub }
  end

  def test_gsub_gc_compact_stress
    EnvUtil.under_gc_compact_stress { assert_equal(S("h<e>ll<o>"), S("hello").gsub(/([aeiou])/, S('<\1>'))) }
  end

  def test_gsub_encoding
    a = S("hello world")
    a.force_encoding Encoding::UTF_8

    b = S("hi")
    b.force_encoding Encoding::US_ASCII

    assert_equal Encoding::UTF_8, a.gsub(/hello/, b).encoding

    c = S("everybody")
    c.force_encoding Encoding::US_ASCII

    assert_equal Encoding::UTF_8, a.gsub(/world/, c).encoding

    assert_equal S("a\u{e9}apos&lt;"), S("a\u{e9}'&lt;").gsub("'", "apos")

    bug9849 = '[ruby-core:62669] [Bug #9849]'
    assert_equal S("\u{3042 3042 3042}!foo!"), S("\u{3042 3042 3042}/foo/").gsub("/", "!"), bug9849
  end

  def test_gsub!
    a = S("hello")
    b = a.dup
    a.gsub!(/[aeiou]/, S('*'))
    assert_equal(S("h*ll*"), a)
    assert_equal(S("hello"), b)

    a = S("hello")
    a.gsub!(/([aeiou])/, S('<\1>'))
    assert_equal(S("h<e>ll<o>"), a)

    a = S("hello")
    a.gsub!(/./) { |s| s[0].to_s + S(' ')}
    assert_equal(S("h e l l o "), a)

    a = S("hello")
    a.gsub!(/(hell)(.)/) { |s| $1.upcase + S('-') + $2 }
    assert_equal(S("HELL-o"), a)

    a = S("hello")
    assert_nil(a.sub!(S('X'), S('Y')))
  end

  def test_gsub_bang_gc_compact_stress
    EnvUtil.under_gc_compact_stress do
      a = S("hello")
      a.gsub!(/([aeiou])/, S('<\1>'))
      assert_equal(S("h<e>ll<o>"), a)
    end
  end

  def test_sub_hash
    assert_equal('azc', S('abc').sub(/b/, "b" => "z"))
    assert_equal('ac', S('abc').sub(/b/, {}))
    assert_equal('a1c', S('abc').sub(/b/, "b" => 1))
    assert_equal('aBc', S('abc').sub(/b/, Hash.new {|h, k| k.upcase }))
    assert_equal('a[\&]c', S('abc').sub(/b/, "b" => '[\&]'))
    assert_equal('aBcabc', S('abcabc').sub(/b/, Hash.new {|h, k| h[k] = k.upcase }))
    assert_equal('aBcdef', S('abcdef').sub(/de|b/, "b" => "B", "de" => "DE"))
  end

  def test_gsub_hash
    assert_equal('azc', S('abc').gsub(/b/, "b" => "z"))
    assert_equal('ac', S('abc').gsub(/b/, {}))
    assert_equal('a1c', S('abc').gsub(/b/, "b" => 1))
    assert_equal('aBc', S('abc').gsub(/b/, Hash.new {|h, k| k.upcase }))
    assert_equal('a[\&]c', S('abc').gsub(/b/, "b" => '[\&]'))
    assert_equal('aBcaBc', S('abcabc').gsub(/b/, Hash.new {|h, k| h[k] = k.upcase }))
    assert_equal('aBcDEf', S('abcdef').gsub(/de|b/, "b" => "B", "de" => "DE"))
  end

  def test_gsub_hash_with_redefined_eql
    assert_separately([], <<~'RUBY')
      class String
        alias _orig_eq ==
        def ==(other) = _orig_eq(other)
        alias _orig_eql? eql?
        def eql?(other)
          ($keys ||= []) << self
          _orig_eql?(other)
        end
      end
      h = { Class.new(String).new("a") => "x" }
      assert_equal("xbx", "aba".gsub(/a/, h))
      20.times { Array.new(100) { "q" * 50 } }
      GC.start
      assert_equal(["a", "a"], $keys)
    RUBY
  end

  def test_hash
    assert_equal(S("hello").hash, S("hello").hash)
    assert_not_equal(S("hello").hash, S("helLO").hash)
    bug4104 = '[ruby-core:33500]'
    assert_not_equal(S("a").hash, S("a\0").hash, bug4104)
    bug9172 = '[ruby-core:58658] [Bug #9172]'
    assert_not_equal(S("sub-setter").hash, S("discover").hash, bug9172)
    assert_equal(S("").hash, S("".encode(Encoding::UTF_32BE)).hash)
    h1, h2 = ["\x80", "\x81"].map {|c| c.b.hash ^ c.hash}
    assert_not_equal(h1, h2)
  end

  def test_hex
    assert_equal(255,  S("0xff").hex)
    assert_equal(-255, S("-0xff").hex)
    assert_equal(255,  S("ff").hex)
    assert_equal(-255, S("-ff").hex)
    assert_equal(0,    S("-ralph").hex)
    assert_equal(-15,  S("-fred").hex)
    assert_equal(15,   S("fred").hex)
  end

  def test_include?
    assert_include(S("foobar"), ?f)
    assert_include(S("foobar"), S("foo"))
    assert_not_include(S("foobar"), S("baz"))
    assert_not_include(S("foobar"), ?z)
  end

  def test_index
    assert_index(0, S("hello"), ?h)
    assert_index(1, S("hello"), S("ell"))
    assert_index(2, S("hello"), /ll./)

    assert_index(3, S("hello"), ?l, 3)
    assert_index(3, S("hello"), S("l"), 3)
    assert_index(3, S("hello"), /l./, 3)

    assert_index(nil, S("hello"), ?z, 3)
    assert_index(nil, S("hello"), S("z"), 3)
    assert_index(nil, S("hello"), /z./, 3)

    assert_index(nil, S("hello"), ?z)
    assert_index(nil, S("hello"), S("z"))
    assert_index(nil, S("hello"), /z./)

    assert_index(0, S(""), S(""))
    assert_index(0, S(""), //)
    assert_index(nil, S(""), S("hello"))
    assert_index(nil, S(""), /hello/)
    assert_index(0, S("hello"), S(""))
    assert_index(0, S("hello"), //)

    s = S("long") * 1000 << "x"
    assert_index(nil, s, S("y"))
    assert_index(4 * 1000, s, S("x"))
    s << "yx"
    assert_index(4 * 1000, s, S("x"))
    assert_index(4 * 1000, s, S("xyx"))

    o = Object.new
    def o.to_str; "bar"; end
    assert_index(3, S("foobarbarbaz"), o)
    assert_raise(TypeError) { S("foo").index(Object.new) }

    assert_index(nil, S("foo"), //, -100)
    assert_index(nil, S("foo"), //, 4)

    assert_index(2, S("abcdbce"), /b\Kc/)

    assert_index(0, S("こんにちは"), ?こ)
    assert_index(1, S("こんにちは"), S("んにち"))
    assert_index(2, S("こんにちは"), /にち./)

    assert_index(0, S("にんにちは"), ?に, 0)
    assert_index(2, S("にんにちは"), ?に, 1)
    assert_index(2, S("にんにちは"), ?に, 2)
    assert_index(nil, S("にんにちは"), ?に, 3)
  end

  def test_insert
    assert_equal("Xabcd", S("abcd").insert(0, 'X'))
    assert_equal("abcXd", S("abcd").insert(3, 'X'))
    assert_equal("abcdX", S("abcd").insert(4, 'X'))
    assert_equal("abXcd", S("abcd").insert(-3, 'X'))
    assert_equal("abcdX", S("abcd").insert(-1, 'X'))
    assert_equal("Xabcd", S("abcd").insert(-5, 'X'))
    assert_equal("こんbarにちは", S("こんにちは").insert(2, 'bar'))

    str = S("abcd")
    assert_same(str, str.insert(2, 'X'))

    assert_raise(IndexError) { S("abcd").insert(5, 'X') }
    assert_raise(IndexError) { S("abcd").insert(-6, 'X') }
    assert_raise(TypeError) { S("abcd").insert(2, 42) }
    assert_raise(FrozenError) { S("abcd").freeze.insert(2, 'X') }
  end

  def test_intern
    assert_equal(:koala, S("koala").intern)
    assert_not_equal(:koala, S("Koala").intern)
  end

  def test_length
    assert_equal(0, S("").length)
    assert_equal(4, S("1234").length)
    assert_equal(6, S("1234\r\n").length)
    assert_equal(7, S("\0011234\r\n").length)
  end

  def test_ljust
    assert_equal(S("hello"),       S("hello").ljust(4))
    assert_equal(S("hello      "), S("hello").ljust(11))
    assert_equal(S("ababababab"), S("").ljust(10, "ab"), Bug2463)
    assert_equal(S("abababababa"), S("").ljust(11, "ab"), Bug2463)
    r = S("").force_encoding(Encoding::UTF_16BE).ljust(1000, "a")
    assert_equal(Encoding::UTF_8, r.encoding)
    assert_equal("a" * 1000, r.b)
  end

  def test_next
    assert_equal(S("abd"), S("abc").next)
    assert_equal(S("z"),   S("y").next)
    assert_equal(S("aaa"), S("zz").next)

    assert_equal(S("124"),  S("123").next)
    assert_equal(S("1000"), S("999").next)

    assert_equal(S("2000aaa"),  S("1999zzz").next)
    assert_equal(S("AAAAA000"), S("ZZZZ999").next)

    assert_equal(S("*+"), S("**").next)

    assert_equal(S("!"), S(" ").next)
    assert_equal(S(""), S("").next)
  end

  def test_next!
    a = S("abc")
    b = a.dup
    assert_equal(S("abd"), a.next!)
    assert_equal(S("abd"), a)
    assert_equal(S("abc"), b)

    a = S("y")
    assert_equal(S("z"), a.next!)
    assert_equal(S("z"), a)

    a = S("zz")
    assert_equal(S("aaa"), a.next!)
    assert_equal(S("aaa"), a)

    a = S("123")
    assert_equal(S("124"), a.next!)
    assert_equal(S("124"), a)

    a = S("999")
    assert_equal(S("1000"), a.next!)
    assert_equal(S("1000"), a)

    a = S("1999zzz")
    assert_equal(S("2000aaa"), a.next!)
    assert_equal(S("2000aaa"), a)

    a = S("ZZZZ999")
    assert_equal(S("AAAAA000"), a.next!)
    assert_equal(S("AAAAA000"), a)

    a = S("**")
    assert_equal(S("*+"), a.next!)
    assert_equal(S("*+"), a)

    a = S(" ")
    assert_equal(S("!"), a.next!)
    assert_equal(S("!"), a)
  end

  def test_oct
    assert_equal(255,  S("0377").oct)
    assert_equal(255,  S("377").oct)
    assert_equal(-255, S("-0377").oct)
    assert_equal(-255, S("-377").oct)
    assert_equal(0,    S("OO").oct)
    assert_equal(24,   S("030OO").oct)
  end

  def test_replace
    a = S("foo")
    assert_equal(S("f"), a.replace(S("f")))

    a = S("foo")
    assert_equal(S("foobar"), a.replace(S("foobar")))

    a = S("foo")
    b = a.replace(S("xyz"))
    assert_equal(S("xyz"), b)

    s = S("foo") * 100
    s2 = ("bar" * 100).dup
    s.replace(s2)
    assert_equal(s2, s)

    s2 = [S("foo")].pack("p")
    s.replace(s2)
    assert_equal(s2, s)

    fs = S("").freeze
    assert_raise(FrozenError) { fs.replace("a") }
    assert_raise(FrozenError) { fs.replace(fs) }
    assert_raise(ArgumentError) { fs.replace() }
    assert_raise(FrozenError) { fs.replace(42) }
  end

  def test_reverse
    assert_equal(S("beta"), S("ateb").reverse)
    assert_equal(S("madamImadam"), S("madamImadam").reverse)

    a=S("beta")
    assert_equal(S("ateb"), a.reverse)
    assert_equal(S("beta"), a)
  end

  def test_reverse!
    a = S("beta")
    b = a.dup
    assert_equal(S("ateb"), a.reverse!)
    assert_equal(S("ateb"), a)
    assert_equal(S("beta"), b)

    assert_equal(S("madamImadam"), S("madamImadam").reverse!)

    a = S("madamImadam")
    assert_equal(S("madamImadam"), a.reverse!)  # ??
    assert_equal(S("madamImadam"), a)
  end

  def test_rindex
    assert_rindex(3, S("hello"), ?l)
    assert_rindex(6, S("ell, hello"), S("ell"))
    assert_rindex(7, S("ell, hello"), /ll./)

    assert_rindex(3, S("hello,lo"), ?l, 3)
    assert_rindex(3, S("hello,lo"), S("l"), 3)
    assert_rindex(3, S("hello,lo"), /l./, 3)

    assert_rindex(nil, S("hello"), ?z,     3)
    assert_rindex(nil, S("hello"), S("z"), 3)
    assert_rindex(nil, S("hello"), /z./,   3)

    assert_rindex(nil, S("hello"), ?z)
    assert_rindex(nil, S("hello"), S("z"))
    assert_rindex(nil, S("hello"), /z./)

    assert_rindex(5, S("hello"), S(""))
    assert_rindex(5, S("hello"), S(""), 5)
    assert_rindex(4, S("hello"), S(""), 4)
    assert_rindex(0, S("hello"), S(""), 0)

    o = Object.new
    def o.to_str; "bar"; end
    assert_rindex(6, S("foobarbarbaz"), o)
    assert_raise(TypeError) { S("foo").rindex(Object.new) }

    assert_rindex(nil, S("foo"), //, -100)

    m = assert_rindex(3, S("foo"), //)
    assert_equal([3, 3], m.offset(0))
    assert_rindex(3, S("foo"), //, 4)

    assert_rindex(5, S("abcdbce"), /b\Kc/)

    assert_rindex(2, S("こんにちは"), ?に)
    assert_rindex(6, S("にちは、こんにちは"), S("にちは"))
    assert_rindex(6, S("にちは、こんにちは"), /にち./)

    assert_rindex(6, S("にちは、こんにちは"), S("にちは"), 7)
    assert_rindex(6, S("にちは、こんにちは"), S("にちは"), -2)
    assert_rindex(6, S("にちは、こんにちは"), S("にちは"), 6)
    assert_rindex(6, S("にちは、こんにちは"), S("にちは"), -3)
    assert_rindex(0, S("にちは、こんにちは"), S("にちは"), 5)
    assert_rindex(0, S("にちは、こんにちは"), S("にちは"), -4)
    assert_rindex(0, S("にちは、こんにちは"), S("にちは"), 1)
    assert_rindex(0, S("にちは、こんにちは"), S("にちは"), 0)

    assert_rindex(0, S("こんにちは"), S("こんにちは"))
    assert_rindex(nil, S("こんにち"), S("こんにちは"))
    assert_rindex(nil, S("こ"), S("こんにちは"))
    assert_rindex(nil, S(""), S("こんにちは"))

    assert_rindex(nil, S("A" * 1024), S("\u{3042}"))

    # exact-size allocations, so a comparison past the last byte leaves them
    assert_rindex(nil, S("A" * 1020 + "\u{3042}A"), S("\u{3042}\u{3044}"))
    assert_rindex(nil, S("\u{3042}" + "A" * 1021), S("\u{3042}" * 1022))

    WIDE_ENCODINGS.each do |enc|
      pattern = "A".encode(enc)
      stray = pattern.b[0]
      assert_nil(S(stray).force_encoding(enc).rindex(pattern), enc.name)
      assert_nil(S("B".encode(enc).b * 2 + stray).force_encoding(enc).rindex(pattern), enc.name)
    end
  end

  def test_rjust
    assert_equal(S("hello"), S("hello").rjust(4))
    assert_equal(S("      hello"), S("hello").rjust(11))
    assert_equal(S("ababababab"), S("").rjust(10, "ab"), Bug2463)
    assert_equal(S("abababababa"), S("").rjust(11, "ab"), Bug2463)
    r = S("").force_encoding(Encoding::UTF_16BE).rjust(1000, "a")
    assert_equal(Encoding::UTF_8, r.encoding)
    assert_equal("a" * 1000, r.b)
  end

  def test_scan
    a = S("cruel world")
    assert_equal([S("cruel"), S("world")],a.scan(/\w+/))
    assert_equal([S("cru"), S("el "), S("wor")],a.scan(/.../))
    assert_equal([[S("cru")], [S("el ")], [S("wor")]],a.scan(/(...)/))

    res = []
    a.scan(/\w+/) { |w| res << w }
    assert_equal([S("cruel"), S("world") ],res)

    res = []
    a.scan(/.../) { |w| res << w }
    assert_equal([S("cru"), S("el "), S("wor")],res)

    res = []
    a.scan(/(...)/) { |w| res << w }
    assert_equal([[S("cru")], [S("el ")], [S("wor")]],res)

    /h/ =~ a
    a.scan(/x/)
    assert_nil($~)

    /h/ =~ a
    a.scan('x')
    assert_nil($~)

    assert_equal(%w[1 2 3], S("a1 a2 a3").scan(/a\K./))
  end

  def test_scan_timeout
    re = Regexp.new('B{10}|(a|aa)+\\1Z', timeout: 0.01)
    s = S("x" * 15 + "B" * 10 + "a" * 5000)
    /(A)/ =~ "A" * 1000
    assert_raise(Regexp::TimeoutError) { s.scan(re) }
    assert_equal("B" * 10, $&)

    s = S("x" * 15 + "B" * 20 + "a" * 5000)
    assert_raise(Regexp::TimeoutError) { s.scan(re) }
    assert_equal(MatchData, $~.class)
    assert_equal("B" * 10, $&)

    assert_raise(Regexp::TimeoutError) { s.gsub(re, "") }
    assert_equal(MatchData, $~.class)
    assert_equal("B" * 10, $&)

    assert_raise(Regexp::TimeoutError) { s.gsub(re, "") }
    assert_equal(true, S("abc").start_with?(/ab/))
    assert_equal(MatchData, $~.class)
    assert_equal("ab", $&)
  end

  def test_scan_gc_compact_stress
    EnvUtil.under_gc_compact_stress { assert_equal([["1a"], ["2b"], ["3c"]], S("1a2b3c").scan(/(\d.)/)) }
  end

  def test_scan_segv
    bug19159 = '[Bug #19159]'
    assert_nothing_raised(Exception, bug19159) do
      ObjectSpace.each_object(MatchData).to_a
      "".scan(//)
      ObjectSpace.each_object(MatchData).to_a.inspect
    end
  end

  def test_size
    assert_equal(0, S("").size)
    assert_equal(4, S("1234").size)
    assert_equal(6, S("1234\r\n").size)
    assert_equal(7, S("\0011234\r\n").size)
  end

  def test_slice
    assert_equal(?A, S("AooBar").slice(0))
    assert_equal(?B, S("FooBaB").slice(-1))
    assert_nil(S("FooBar").slice(6))
    assert_nil(S("FooBar").slice(-7))

    assert_equal(S("Foo"), S("FooBar").slice(0,3))
    assert_equal(S(S("Bar")), S("FooBar").slice(-3,3))
    assert_nil(S("FooBar").slice(7,2))     # Maybe should be six?
    assert_nil(S("FooBar").slice(-7,10))

    assert_equal(S("Foo"), S("FooBar").slice(0..2))
    assert_equal(S("Bar"), S("FooBar").slice(-3..-1))
    assert_equal(S(""), S("FooBar").slice(6..2))
    assert_nil(S("FooBar").slice(-10..-7))

    assert_equal(S("Foo"), S("FooBar").slice(/^F../))
    assert_equal(S("Bar"), S("FooBar").slice(/..r$/))
    assert_nil(S("FooBar").slice(/xyzzy/))
    assert_nil(S("FooBar").slice(/plugh/))

    assert_equal(S("Foo"), S("FooBar").slice(S("Foo")))
    assert_equal(S("Bar"), S("FooBar").slice(S("Bar")))
    assert_nil(S("FooBar").slice(S("xyzzy")))
    assert_nil(S("FooBar").slice(S("plugh")))

    bug9882 = '[ruby-core:62842] [Bug #9882]'
    substr = S("\u{30c6 30b9 30c8 2019}#{bug9882}").slice(4..-1)
    assert_equal(S(bug9882).hash, substr.hash, bug9882)
    assert_predicate(substr, :ascii_only?, bug9882)
  end

  def test_slice!
    a = S("AooBar")
    b = a.dup
    assert_equal(?A, a.slice!(0))
    assert_equal(S("ooBar"), a)
    assert_equal(S("AooBar"), b)

    a = S("FooBar")
    assert_equal(?r,a.slice!(-1))
    assert_equal(S("FooBa"), a)

    a = S("FooBar")
    assert_nil( a.slice!(6) )
    assert_nil( a.slice!(6r) )
    assert_equal(S("FooBar"), a)

    assert_nil( a.slice!(-7) )
    assert_equal(S("FooBar"), a)

    a = S("FooBar")
    assert_equal(S("Foo"), a.slice!(0,3))
    assert_equal(S("Bar"), a)

    a = S("FooBar")
    assert_equal(S("Bar"), a.slice!(-3,3))
    assert_equal(S("Foo"), a)

    a=S("FooBar")
    assert_nil(a.slice!(7,2))      # Maybe should be six?
    assert_equal(S("FooBar"), a)
    assert_nil(a.slice!(-7,10))
    assert_equal(S("FooBar"), a)

    a=S("FooBar")
    assert_equal(S("Foo"), a.slice!(0..2))
    assert_equal(S("Bar"), a)

    a=S("FooBar")
    assert_equal(S("Bar"), a.slice!(-3..-1))
    assert_equal(S("Foo"), a)

    a=S("FooBar")
    assert_equal(S(""), a.slice!(6..2))
    assert_equal(S("FooBar"), a)
    assert_nil(a.slice!(-10..-7))
    assert_equal(S("FooBar"), a)

    a=S("FooBar")
    assert_equal(S("Foo"), a.slice!(/^F../))
    assert_equal(S("Bar"), a)

    a=S("FooBar")
    assert_equal(S("Bar"), a.slice!(/..r$/))
    assert_equal(S("Foo"), a)

    a=S("FooBar")
    assert_nil(a.slice!(/xyzzy/))
    assert_equal(S("FooBar"), a)
    assert_nil(a.slice!(/plugh/))
    assert_equal(S("FooBar"), a)

    a=S("FooBar")
    assert_equal(S("Foo"), a.slice!(S("Foo")))
    assert_equal(S("Bar"), a)

    a=S("FooBar")
    assert_equal(S("Bar"), a.slice!(S("Bar")))
    assert_equal(S("Foo"), a)

    a = S("foo")
    assert_raise(ArgumentError) { a.slice! }
  end

  def test_slice_bang_string_modified
    obj = Object.new
    s = S("x" + "l" * 3999)
    obj.define_singleton_method(:to_int) do
      s.clear
      0
    end
    assert_nil(s.slice!(/l+$/, obj))
  end

  def test_slice_bang_to_int_freezes_receiver
    s = S("abc")
    obj = Object.new
    obj.define_singleton_method(:to_int) { s.freeze; 1 }
    assert_raise(FrozenError) { s.slice!(obj) }
    assert_equal(S("abc"), s)
  end

  def test_slice_bang_middle_updates_coderange
    # Removing bytes after the start kept the receiver's old coderange, so an
    # ASCII-only result was not eql?-consistent with its hash.
    [["é"], [1], [1, 1], [1..], [/é/]].each do |args|
      s = S("aé")
      s.valid_encoding?
      s.slice!(*args)
      assert_equal(S("a"), s, args.inspect)
      assert_predicate(s, :ascii_only?, args.inspect)
      assert_equal("a".b.hash, s.hash, args.inspect)
      assert_equal(1, {"a".b => 1}[s], args.inspect)
    end

    s = S("a\xFFb")
    s.valid_encoding?
    s.slice!(1)
    assert_predicate(s, :valid_encoding?)

    s = S("aaaaaa")
    obj = Object.new
    obj.define_singleton_method(:to_int) do
      s.replace("abcあ")
      2
    end
    s.slice!(/(aaaa)(aa)/, obj)
    assert_equal("abc\xE3".b, s.b)
    assert_not_predicate(s, :valid_encoding?)
  end

  def test_split
    fs, $; = $;, nil
    assert_equal([S("a"), S("b"), S("c")], S(" a   b\t c ").split)
    assert_equal([S("a"), S("b"), S("c")], S(" a   b\t c ").split(S(" ")))

    assert_equal([S(" a "), S(" b "), S(" c ")], S(" a | b | c ").split(S("|")))

    assert_equal([S("a"), S("b"), S("c")], S("aXXbXXcXX").split(/X./))

    assert_equal([S("a"), S("b"), S("c")], S("abc").split(//))

    assert_equal([S("a|b|c")], S("a|b|c").split(S('|'), 1))

    assert_equal([S("a"), S("b|c")], S("a|b|c").split(S('|'), 2))
    assert_equal([S("a"), S("b"), S("c")], S("a|b|c").split(S('|'), 3))

    assert_equal([S("a"), S("b"), S("c"), S("")], S("a|b|c|").split(S('|'), -1))
    assert_equal([S("a"), S("b"), S("c"), S(""), S("")], S("a|b|c||").split(S('|'), -1))

    assert_equal([S("a"), S(""), S("b"), S("c")], S("a||b|c|").split(S('|')))
    assert_equal([S("a"), S(""), S("b"), S("c"), S("")], S("a||b|c|").split(S('|'), -1))

    assert_equal([], S("").split(//, 1))
  ensure
    EnvUtil.suppress_warning {$; = fs}
  end

  def test_split_with_block
    fs, $; = $;, nil
    result = []; S(" a   b\t c ").split {|s| result << s}
    assert_equal([S("a"), S("b"), S("c")], result)
    result = []; S(" a   b\t c ").split(S(" ")) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c")], result)

    result = []; S(" a | b | c ").split(S("|")) {|s| result << s}
    assert_equal([S(" a "), S(" b "), S(" c ")], result)

    result = []; S("aXXbXXcXX").split(/X./) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c")], result)

    result = []; S("abc").split(//) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c")], result)

    result = []; S("a|b|c").split(S('|'), 1) {|s| result << s}
    assert_equal([S("a|b|c")], result)

    result = []; S("a|b|c").split(S('|'), 2) {|s| result << s}
    assert_equal([S("a"), S("b|c")], result)
    result = []; S("a|b|c").split(S('|'), 3) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c")], result)

    result = []; S("a|b|c|").split(S('|'), -1) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c"), S("")], result)
    result = []; S("a|b|c||").split(S('|'), -1) {|s| result << s}
    assert_equal([S("a"), S("b"), S("c"), S(""), S("")], result)

    result = []; S("a||b|c|").split(S('|')) {|s| result << s}
    assert_equal([S("a"), S(""), S("b"), S("c")], result)
    result = []; S("a||b|c|").split(S('|'), -1) {|s| result << s}
    assert_equal([S("a"), S(""), S("b"), S("c"), S("")], result)

    result = []; S("").split(//, 1) {|s| result << s}
    assert_equal([], result)

    result = []; S("aaa,bbb,ccc,ddd").split(/,/) {|s| result << s.gsub(/./, "A")}
    assert_equal(["AAA"]*4, result)

    s = S("abc ") * 20
    assert_raise(RuntimeError) {
      10.times do
        s.split {s.prepend("xxx" * 100)}
      end
    }
  ensure
    EnvUtil.suppress_warning {$; = fs}
  end

  def test_fs
    return unless @cls == String

    begin
      fs = $;
      assert_deprecated_warning(/non-nil '\$;'/) {$; = "x"}
      assert_raise_with_message(TypeError, /\$;/) {$; = []}
    ensure
      EnvUtil.suppress_warning {$; = fs}
    end
    name = "\u{5206 5217}"
    assert_separately([], "#{<<~"do;"}\n#{<<~"end;"}")
    do;
      alias $#{name} $;
      assert_deprecated_warning(/\\$#{name}/) { $#{name} = "" }
      assert_raise_with_message(TypeError, /\\$#{name}/) { $#{name} = 1 }
    end;
  end

  def test_fs_gc
    return unless @cls == String

    assert_separately(%W[-W0], "#{<<~"begin;"}\n#{<<~'end;'}")
    bug = '[ruby-core:79582] $; must not be GCed'
    begin;
      $; = " "
      $a = nil
      alias $; $a
      alias $-F $a
      GC.start
      assert_equal([], "".split, bug)
    end;
  end

  def test_split_encoding
    bug6206 = '[ruby-dev:45441]'
    Encoding.list.each do |enc|
      next unless enc.ascii_compatible?
      s = S("a:".force_encoding(enc))
      assert_equal([enc]*2, s.split(":", 2).map(&:encoding), bug6206)
    end
  end

  def test_split_wchar
    bug8642 = '[ruby-core:56036] [Bug #8642]'
    WIDE_ENCODINGS.each do |enc|
      s = S("abc,def".encode(enc))
      assert_equal(["abc", "def"].map {|c| c.encode(enc)},
                   s.split(",".encode(enc)),
                   "#{bug8642} in #{enc.name}")
    end
  end

  def test_split_invalid_sequence
    bug10886 = '[ruby-core:68229] [Bug #10886]'
    broken = S("\xa1".force_encoding("utf-8"))
    assert_raise(ArgumentError, bug10886) {
      S("a,b").split(broken)
    }
  end

  def test_split_invalid_argument
    assert_raise(TypeError) {
      S("a,b").split(BasicObject.new)
    }
  end

  def test_split_dupped
    s = "abc"
    s.split("b", 1).map(&:upcase!)
    assert_equal("abc", s)
  end

  def test_split_lookbehind
    assert_equal([S("ab"), S("d")], S("abcd").split(/(?<=b)c/))
    assert_equal([S("ab"), S("d")], S("abcd").split(/b\Kc/))
  end

  def test_squeeze
    assert_equal(S("abc"), S("aaabbbbccc").squeeze)
    assert_equal(S("aa bb cc"), S("aa   bb      cc").squeeze(S(" ")))
    assert_equal(S("BxTyWz"), S("BxxxTyyyWzzzzz").squeeze(S("a-z")))
  end

  def test_squeeze!
    a = S("aaabbbbccc")
    b = a.dup
    assert_equal(S("abc"), a.squeeze!)
    assert_equal(S("abc"), a)
    assert_equal(S("aaabbbbccc"), b)

    a = S("aa   bb      cc")
    assert_equal(S("aa bb cc"), a.squeeze!(S(" ")))
    assert_equal(S("aa bb cc"), a)

    a = S("BxxxTyyyWzzzzz")
    assert_equal(S("BxTyWz"), a.squeeze!(S("a-z")))
    assert_equal(S("BxTyWz"), a)

    a=S("The quick brown fox")
    assert_nil(a.squeeze!)
  end

  def test_start_with?
    assert_send([S("hello"), :start_with?, S("hel")])
    assert_not_send([S("hello"), :start_with?, S("el")])
    assert_send([S("hello"), :start_with?, S("el"), S("he")])
    assert_send([S("\xFF\xFE"), :start_with?, S("\xFF")])
    assert_send([S("hello\xBE"), :start_with?, S("hello")])
    assert_not_send([S("\u{c4}"), :start_with?, S("\xC3")])

    bug5536 = '[ruby-core:40623]'
    assert_raise(TypeError, bug5536) {S("str").start_with? :not_convertible_to_string}
  end

  def test_start_with_regexp
    assert_equal(true, S("hello").start_with?(/hel/))
    assert_equal("hel", $&)
    assert_equal(false, S("hello").start_with?(/el/))
    assert_nil($&)
  end

  def test_start_with_timeout_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", "[Bug #20653]", rss: true, samples: 2..100)
      regex = Regexp.new("^#{"(a*)" * 10_000}x$", timeout: 0.000001)
      str = "a" * 1_000_000 + "x"
    begin;
      10.times do
        str.start_with?(regex)
      rescue
      end
    end;
  end

  def test_strip
    assert_equal(S("x"), S("      x        ").strip)
    assert_equal(S("x"), S(" \n\r\t     x  \t\r\n\n      ").strip)
    assert_equal(S("x"), S("\x00x\x00").strip)

    assert_equal("0b0 ".force_encoding("UTF-16BE"),
                 S("\x00 0b0 ").force_encoding("UTF-16BE").strip)
    assert_equal("0\x000b0 ".force_encoding("UTF-16BE"),
                 S("0\x000b0 ").force_encoding("UTF-16BE").strip)
  end

  def test_strip!
    a = S("      x        ")
    b = a.dup
    assert_equal(S("x") ,a.strip!)
    assert_equal(S("x") ,a)
    assert_equal(S("      x        "), b)

    a = S(" \n\r\t     x  \t\r\n\n      ")
    assert_equal(S("x"), a.strip!)
    assert_equal(S("x"), a)

    a = S("\x00x\x00")
    assert_equal(S("x"), a.strip!)
    assert_equal(S("x"), a)

    a = S("x")
    assert_nil(a.strip!)
    assert_equal(S("x") ,a)
  end

  def test_strip_with_selectors
    assert_equal(S("abc"), S("---abc+++").strip("-+"))
    assert_equal(S("abc"), S("+++abc---").strip("-+"))
    assert_equal(S("abc"), S("+-+abc-+-").strip("-+"))
    assert_equal(S(""), S("---+++").strip("-+"))
    assert_equal(S("abc   "), S("---abc   ").strip("-"))
    assert_equal(S("   abc"), S("   abc+++").strip("+"))

    # Test with multibyte characters
    assert_equal(S("abc"), S("あああabcいいい").strip("あい"))
    assert_equal(S("abc"), S("いいいabcあああ").strip("あい"))

    # Test with NUL characters
    assert_equal(S("abc\0"), S("---abc\0--").strip("-"))
    assert_equal(S("\0abc"), S("--\0abc---").strip("-"))

    # Test without modification
    assert_equal(S("abc"), S("abc").strip("-+"))
    assert_equal(S("abc"), S("abc").strip(""))

    # Test with range
    assert_equal(S("abc"), S("012abc345").strip("0-9"))
    assert_equal(S("abc"), S("012abc345").strip("^a-z"))

    # Test with multiple selectors
    assert_equal(S("4abc56"), S("01234abc56789").strip("0-9", "^4-6"))
  end

  def test_strip_bang_with_chars
    a = S("---abc+++")
    assert_equal(S("abc"), a.strip!("-+"))
    assert_equal(S("abc"), a)

    a = S("+++abc---")
    assert_equal(S("abc"), a.strip!("-+"))
    assert_equal(S("abc"), a)

    a = S("abc")
    assert_nil(a.strip!("-+"))
    assert_equal(S("abc"), a)

    # Test with multibyte characters
    a = S("あああabcいいい")
    assert_equal(S("abc"), a.strip!("あい"))
    assert_equal(S("abc"), a)
  end

  def test_strip_bang_with_chars_updates_coderange
    {strip!: "あabcい", lstrip!: "あabc", rstrip!: "abcい"}.each do |m, str|
      a = S(str)
      a.ascii_only?
      a.__send__(m, "あい")
      assert_equal(S("abc"), a, m)
      assert_predicate(a, :ascii_only?, m)
      assert_equal(S("abc").hash, a.hash, m)
    end
  end

  def test_lstrip_with_selectors
    assert_equal(S("abc+++"), S("---abc+++").lstrip("-"))
    assert_equal(S("abc---"), S("+++abc---").lstrip("+"))
    assert_equal(S("abc"), S("---abc").lstrip("-"))
    assert_equal(S(""), S("---").lstrip("-"))

    # Test with multibyte characters
    assert_equal(S("abcいいい"), S("あああabcいいい").lstrip("あ"))

    # Test with NUL characters
    assert_equal(S("\0abc+++"), S("--\0abc+++").lstrip("-"))

    # Test without modification
    assert_equal(S("abc"), S("abc").lstrip("-"))

    # Test with range
    assert_equal(S("abc345"), S("012abc345").lstrip("0-9"))

    # Test with multiple selectors
    assert_equal(S("4abc56789"), S("01234abc56789").lstrip("0-9", "^4-6"))
  end

  def test_lstrip_bang_with_chars
    a = S("---abc+++")
    assert_equal(S("abc+++"), a.lstrip!("-"))
    assert_equal(S("abc+++"), a)

    a = S("abc")
    assert_nil(a.lstrip!("-"))
    assert_equal(S("abc"), a)
  end

  def test_rstrip_with_selectors
    assert_equal(S("---abc"), S("---abc+++").rstrip("+"))
    assert_equal(S("+++abc"), S("+++abc---").rstrip("-"))
    assert_equal(S("abc"), S("abc+++").rstrip("+"))
    assert_equal(S(""), S("+++").rstrip("+"))

    # Test with multibyte characters
    assert_equal(S("あああabc"), S("あああabcいいい").rstrip("い"))

    # Test with NUL characters
    assert_equal(S("---abc\0"), S("---abc\0++").rstrip("+"))

    # Test without modification
    assert_equal(S("abc"), S("abc").rstrip("-"))

    # Test with range
    assert_equal(S("012abc"), S("012abc345").rstrip("0-9"))

    # Test with multiple selectors
    assert_equal(S("01234abc56"), S("01234abc56789").rstrip("0-9", "^4-6"))
  end

  def test_rstrip_bang_with_chars
    a = S("---abc+++")
    assert_equal(S("---abc"), a.rstrip!("+"))
    assert_equal(S("---abc"), a)

    a = S("abc")
    assert_nil(a.rstrip!("+"))
    assert_equal(S("abc"), a)
  end

  def test_strip_selector_modifying_receiver
    [:strip, :strip!, :lstrip, :lstrip!, :rstrip, :rstrip!].each do |m|
      s = S("-" * 100 + "abc" + "-" * 100)
      obj = Object.new
      obj.define_singleton_method(:to_str) do
        s.clear
        "-"
      end

      if m.end_with?("!")
        assert_nil(s.public_send(m, obj), "String##{m}")
      else
        assert_equal("", s.public_send(m, obj), "String##{m}")
      end
    end
  end

  def test_sub
    assert_equal(S("h*llo"),    S("hello").sub(/[aeiou]/, S('*')))
    assert_equal(S("h<e>llo"),  S("hello").sub(/([aeiou])/, S('<\1>')))
    assert_equal(S("h ello"), S("hello").sub(/./) {
                   |s| s[0].to_s + S(' ')})
    assert_equal(S("HELL-o"),   S("hello").sub(/(hell)(.)/) {
                   |s| $1.upcase + S('-') + $2
                   })
    assert_equal(S("h<e>llo"),  S("hello").sub('e', S('<\0>')))

    assert_equal(S("a\\aba"), S("ababa").sub(/b/, '\\'))
    assert_equal(S("ab\\aba"), S("ababa").sub(/(b)/, '\1\\'))
    assert_equal(S("ababa"), S("ababa").sub(/(b)/, '\1'))
    assert_equal(S("ababa"), S("ababa").sub(/(b)/, '\\1'))
    assert_equal(S("a\\1aba"), S("ababa").sub(/(b)/, '\\\1'))
    assert_equal(S("a\\1aba"), S("ababa").sub(/(b)/, '\\\\1'))
    assert_equal(S("a\\baba"), S("ababa").sub(/(b)/, '\\\\\1'))

    assert_equal(S("a--ababababababababab"),
		 S("abababababababababab").sub(/(b)/, '-\9-'))
    assert_equal(S("1-b-0"),
		 S("1b2b3b4b5b6b7b8b9b0").
		 sub(/(b).(b).(b).(b).(b).(b).(b).(b).(b)/, '-\9-'))
    assert_equal(S("1-b-0"),
		 S("1b2b3b4b5b6b7b8b9b0").
		 sub(/(b).(b).(b).(b).(b).(b).(b).(b).(b)/, '-\\9-'))
    assert_equal(S("1-\\9-0"),
		 S("1b2b3b4b5b6b7b8b9b0").
		 sub(/(b).(b).(b).(b).(b).(b).(b).(b).(b)/, '-\\\9-'))
    assert_equal(S("k"),
		 S("1a2b3c4d5e6f7g8h9iAjBk").
		 sub(/.(.).(.).(.).(.).(.).(.).(.).(.).(.).(.).(.)/, '\+'))

    assert_equal(S("ab\\aba"), S("ababa").sub(/b/, '\&\\'))
    assert_equal(S("ababa"), S("ababa").sub(/b/, '\&'))
    assert_equal(S("ababa"), S("ababa").sub(/b/, '\\&'))
    assert_equal(S("a\\&aba"), S("ababa").sub(/b/, '\\\&'))
    assert_equal(S("a\\&aba"), S("ababa").sub(/b/, '\\\\&'))
    assert_equal(S("a\\baba"), S("ababa").sub(/b/, '\\\\\&'))

    o = Object.new
    def o.to_str; "bar"; end
    assert_equal("fooBARbaz", S("foobarbaz").sub(o, "BAR"))

    assert_raise(TypeError) { S("foo").sub(Object.new, "") }

    assert_raise(ArgumentError) { S("foo").sub }

    assert_raise(IndexError) { "foo"[/(?:(o$)|(x))/, 2] = 'bar' }

    o = Object.new
    def o.to_s; self; end
    assert_match(/^foo#<Object:0x.*>baz$/, S("foobarbaz").sub("bar") { o })

    assert_equal(S("Abc"), S("abc").sub("a", "A"))
    m = nil
    assert_equal(S("Abc"), S("abc").sub("a") {m = $~; "A"})
    assert_equal(S("a"), m[0])
    assert_equal(/a/, m.regexp)
    bug = '[ruby-core:78686] [Bug #13042] other than regexp has no name references'
    assert_raise_with_message(IndexError, /oops/, bug) {
      S('hello').gsub('hello', '\k<oops>')
    }
  end

  def test_sub_gc_compact_stress
    EnvUtil.under_gc_compact_stress do
      m = /&(?<foo>.*?);/.match(S("aaa &amp; yyy"))
      assert_equal("amp", m["foo"])

      assert_equal("aaa [amp] yyy", S("aaa &amp; yyy").sub(/&(?<foo>.*?);/, S('[\k<foo>]')))
    end
  end

  def test_sub!
    a = S("hello")
    b = a.dup
    a.sub!(/[aeiou]/, S('*'))
    assert_equal(S("h*llo"), a)
    assert_equal(S("hello"), b)

    a = S("hello")
    a.sub!(/([aeiou])/, S('<\1>'))
    assert_equal(S("h<e>llo"), a)

    a = S("hello")
    a.sub!(/./) { |s| s[0].to_s + S(' ')}
    assert_equal(S("h ello"), a)

    a = S("hello")
    a.sub!(/(hell)(.)/) { |s| $1.upcase + S('-') + $2 }
    assert_equal(S("HELL-o"), a)

    a=S("hello")
    assert_nil(a.sub!(/X/, S('Y')))

    bug16105 = '[Bug #16105] heap-use-after-free'
    a = S("ABCDEFGHIJKLMNOPQRSTUVWXYZ012345678")
    b = a.dup
    c = a.slice(1, 100)
    assert_equal("AABCDEFGHIJKLMNOPQRSTUVWXYZ012345678", b.sub!(c, b), bug16105)
  end

  def test_succ
    assert_equal(S("abd"), S("abc").succ)
    assert_equal(S("z"),   S("y").succ)
    assert_equal(S("aaa"), S("zz").succ)

    assert_equal(S("124"),  S("123").succ)
    assert_equal(S("1000"), S("999").succ)
    assert_equal(S("2.000"), S("1.999").succ)

    assert_equal(S("No.10"), S("No.9").succ)
    assert_equal(S("2000aaa"),  S("1999zzz").succ)
    assert_equal(S("AAAAA000"), S("ZZZZ999").succ)
    assert_equal(S("*+"), S("**").succ)

    assert_equal("abce", S("abcd").succ)
    assert_equal("THX1139", S("THX1138").succ)
    assert_equal("<\<koalb>>", S("<\<koala>>").succ)
    assert_equal("2000aaa", S("1999zzz").succ)
    assert_equal("AAAA0000", S("ZZZ9999").succ)
    assert_equal("**+", S("***").succ)

    assert_equal("!", S(" ").succ)
    assert_equal("", S("").succ)

    bug = '[ruby-core:83062] [Bug #13952]'
    s = S("\xff").b
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.succ, :ascii_only?, bug)

    s = S("\x7F").force_encoding("ISO-8859-1")
    assert_predicate(s, :ascii_only?)
    assert_not_predicate(s.succ, :ascii_only?)
    assert_raise(Encoding::CompatibilityError) { s.succ + "\u00e9" }
  end

  def test_succ!
    a = S("abc")
    b = a.dup
    assert_equal(S("abd"), a.succ!)
    assert_equal(S("abd"), a)
    assert_equal(S("abc"), b)

    a = S("y")
    assert_equal(S("z"), a.succ!)
    assert_equal(S("z"), a)

    a = S("zz")
    assert_equal(S("aaa"), a.succ!)
    assert_equal(S("aaa"), a)

    a = S("123")
    assert_equal(S("124"), a.succ!)
    assert_equal(S("124"), a)

    a = S("999")
    assert_equal(S("1000"), a.succ!)
    assert_equal(S("1000"), a)

    a = S("1999zzz")
    assert_equal(S("2000aaa"), a.succ!)
    assert_equal(S("2000aaa"), a)

    a = S("ZZZZ999")
    assert_equal(S("AAAAA000"), a.succ!)
    assert_equal(S("AAAAA000"), a)

    a = S("**")
    assert_equal(S("*+"), a.succ!)
    assert_equal(S("*+"), a)

    a = S("No.9")
    assert_equal(S("No.10"), a.succ!)
    assert_equal(S("No.10"), a)

    a = S(" ")
    assert_equal(S("!"), a.succ!)
    assert_equal(S("!"), a)

    a = S("")
    assert_equal(S(""), a.succ!)
    assert_equal(S(""), a)

    assert_equal("aaaaaaaaaaaa", S("zzzzzzzzzzz").succ!)
    assert_equal("aaaaaaaaaaaaaaaaaaaaaaaa", S("zzzzzzzzzzzzzzzzzzzzzzz").succ!)
  end

  def test_sum
    n = S("\001\001\001\001\001\001\001\001\001\001\001\001\001\001\001")
    assert_equal(15, n.sum)
    n += S("\001")
    assert_equal(16, n.sum(17))
    n[0] = 2.chr
    assert_not_equal(15, n.sum)
    assert_equal(17, n.sum(0))
    assert_equal(17, n.sum(-1))
  end

  def check_sum(str, bits=16)
    sum = 0
    str.each_byte {|c| sum += c}
    sum = sum & ((1 << bits) - 1) if bits != 0
    assert_equal(sum, str.sum(bits))
  end

  def test_sum_2
    assert_equal(0, S("").sum)
    assert_equal(294, S("abc").sum)
    check_sum("abc")
    check_sum("\x80")
    -3.upto(70) {|bits|
      check_sum("xyz", bits)
    }
  end

  def test_sum_long
    s8421505 = "\xff" * 8421505
    assert_equal(127, s8421505.sum(31))
    assert_equal(2147483775, s8421505.sum(0))
    s16843010 = ("\xff" * 16843010)
    assert_equal(254, s16843010.sum(32))
    assert_equal(4294967550, s16843010.sum(0))
  end

  def test_swapcase
    assert_equal(S("hi&LOW"), S("HI&low").swapcase)
    s = S("")
    assert_not_same(s, s.swapcase)
  end

  def test_swapcase!
    a = S("hi&LOW")
    b = a.dup
    assert_equal(S("HI&low"), a.swapcase!)
    assert_equal(S("HI&low"), a)
    assert_equal(S("hi&LOW"), b)

    a = S("$^#^%$#!!")
    assert_nil(a.swapcase!)
    assert_equal(S("$^#^%$#!!"), a)
  end

  def test_to_f
    assert_equal(344.3,     S("344.3").to_f)
    assert_equal(5.9742e24, S("5.9742e24").to_f)
    assert_equal(98.6,      S("98.6 degrees").to_f)
    assert_equal(0.0,       S("degrees 100.0").to_f)
    assert_equal([ 0.0].pack('G'), [S(" 0.0").to_f].pack('G'))
    assert_equal([-0.0].pack('G'), [S("-0.0").to_f].pack('G'))
  end

  def test_to_i
    assert_equal(1480, S("1480ft/sec").to_i)
    assert_equal(0,    S("speed of sound in water @20C = 1480ft/sec)").to_i)
    assert_equal(0, S(" 0").to_i)
    assert_equal(0, S("+0").to_i)
    assert_equal(0, S("-0").to_i)
    assert_equal(0, S("--0").to_i)
    assert_equal(16, S("0x10").to_i(0))
    assert_equal(16, S("0X10").to_i(0))
    assert_equal(2, S("0b10").to_i(0))
    assert_equal(2, S("0B10").to_i(0))
    assert_equal(8, S("0o10").to_i(0))
    assert_equal(8, S("0O10").to_i(0))
    assert_equal(10, S("0d10").to_i(0))
    assert_equal(10, S("0D10").to_i(0))
    assert_equal(8, S("010").to_i(0))
    assert_raise(ArgumentError) { S("010").to_i(-10) }
    2.upto(36) {|radix|
      assert_equal(radix, S("10").to_i(radix))
      assert_equal(radix**2, S("100").to_i(radix))
    }
    assert_raise(ArgumentError) { S("0").to_i(1) }
    assert_raise(ArgumentError) { S("0").to_i(37) }
    assert_equal(0, S("z").to_i(10))
    assert_equal(12, S("1_2").to_i(10))
    assert_equal(0x40000000, S("1073741824").to_i(10))
    assert_equal(0x4000000000000000, S("4611686018427387904").to_i(10))
    assert_equal(1, S("1__2").to_i(10))
    assert_equal(1, S("1_z").to_i(10))

    bug6192 = '[ruby-core:43566]'
    assert_raise(Encoding::CompatibilityError, bug6192) {S("0".encode("utf-16be")).to_i}
    assert_raise(Encoding::CompatibilityError, bug6192) {S("0".encode("utf-16le")).to_i}
    assert_raise(Encoding::CompatibilityError, bug6192) {S("0".encode("utf-32be")).to_i}
    assert_raise(Encoding::CompatibilityError, bug6192) {S("0".encode("utf-32le")).to_i}
    assert_raise(Encoding::CompatibilityError, bug6192) {S("0".encode("iso-2022-jp")).to_i}
  end

  def test_to_s
    a = S("me")
    assert_equal("me", a.to_s)
    assert_equal(a.__id__, a.to_s.__id__) if @cls == String
  end

  def test_to_str
    a = S("me")
    assert_equal("me", a.to_s)
    assert_equal(a.__id__, a.to_s.__id__) if @cls == String

    o = Object.new
    def o.to_str
      "at"
    end
    assert_equal("meat", a.concat(o))

    o = Object.new
    def o.to_str
      foo_bar()
    end
    assert_match(/foo_bar/, assert_raise(NoMethodError) {a.concat(o)}.message)
  end

  def test_tr
    assert_equal(S("hippo"), S("hello").tr(S("el"), S("ip")))
    assert_equal(S("*e**o"), S("hello").tr(S("^aeiou"), S("*")))
    assert_equal(S("hal"),   S("ibm").tr(S("b-z"), S("a-z")))

    a = S("abc".force_encoding(Encoding::US_ASCII))
    assert_equal(Encoding::US_ASCII, a.tr(S("z"), S("\u0101")).encoding, '[ruby-core:22326]')

    assert_equal("a".hash, S("a").tr("a", "\u0101").tr("\u0101", "a").hash, '[ruby-core:22328]')
    assert_equal(true, S("\u0101").tr("\u0101", "a").ascii_only?)
    assert_equal(true, S("\u3041").tr("\u3041", "a").ascii_only?)
    assert_equal(false, S("\u3041\u3042").tr("\u3041", "a").ascii_only?)

    bug6156 = '[ruby-core:43335]'
    bug13950 = '[ruby-core:83056] [Bug #13950]'
    str, range, star = %w[b a-z *].map{|s|s.encode("utf-16le")}
    result = str.tr(range, star)
    assert_equal(star, result, bug6156)
    assert_not_predicate(str, :ascii_only?)
    assert_not_predicate(star, :ascii_only?)
    assert_not_predicate(result, :ascii_only?, bug13950)

    assert_equal(S("XYC"), S("ABC").tr("A-AB", "XY"))

    assert_equal(S("aああ"), S("abc").tr("^a", "あ"))
    result = S("abc").tr("^a", "é")
    assert_equal(S("aéé"), result)
    assert_not_predicate(result, :ascii_only?)
    result = S("abc").b.tr("^a".b, "\xB0".b)
    assert_equal("a\xB0\xB0".b, result)
    assert_not_predicate(result, :ascii_only?)
  end

  def test_tr_hash
    assert_equal S(("A"*16 + "x" + "B"*3)), S(("A"*16  + "<" + "B"*3)).tr({"<"=>"x"})
    assert_equal S(("x"+"A"*16 + "B"*3)), S(("<"+"A"*16 + "B"*3)).tr({"<"=>"x"})
    assert_equal S(("."*15 + "<" * 17)), S(("."*15  + "x"*17)).tr({"x"=>"<"})

    assert_equal(S("01@3456789abcdefgHij"), S("0123456789abcdefghij").tr("h" => "H", "2" => "@"))
    assert_equal(S("UL" * 16 ), S("\u2028<" * 16).tr("\u2028" => "U", "<" => "L"))
    assert_equal(S("U\u2029" * 16 ), S("\u2028\u2029" * 16).tr("\u2028" => "U"))

    # Many keys
    expected = S(("a".."z").to_a.join)
    replacements = ("A".."Z").to_h { |k| [k, k.downcase] }
    actual = S(("A".."Z").to_a.join.tr(replacements))
    assert_equal(expected, actual)

    cesu = "\xED\xA0\x80\xED\xB0\x80"
    (8..40).each do |n|
      expected = ("BB" * n + cesu).force_encoding("CESU-8")
      assert_equal(expected, S(("A" * n + cesu).force_encoding("CESU-8")).tr("A" => "BB"))
    end
  end

  def test_tr_hash_broken_pairs
    # A broken key used to match inside valid characters, and a broken key or
    # value produced a broken result cached as valid.
    assert_raise(ArgumentError) { S("あい").tr("\x81" => "X") }
    assert_raise(ArgumentError) { S("abc").tr("a" => "\xFF") }

    eucjp = ->(s) { s.b.force_encoding("EUC-JP") }
    assert_raise(ArgumentError) { S(eucjp["a\xA4\xA2"]).tr(eucjp["\xA2"] => eucjp["X"]) }
    assert_raise(ArgumentError) { S(eucjp["abc"]).tr(eucjp["a"] => eucjp["\xA4"]) }

    utf16 = "aAb".encode("UTF-16LE")
    assert_raise(ArgumentError) { S(utf16).tr("\x41".b.force_encoding("UTF-16LE") => "X".encode("UTF-16LE")) }

    str = S("abc")
    assert_raise(ArgumentError) { str.tr!("a" => "\xFF") }
    assert_equal(S("abc"), str)
  end

  def test_tr_hash_modify
    replacements = {}
    obj = Object.new
    obj.define_singleton_method(:to_str) do
      replacements.clear
      "a"
    end
    replacements[obj] = "x"
    ("b".."z").each { |c| replacements[c] = (c.ord + 1).chr }
    assert_equal(S("xb"), S("ab").tr(replacements))
  end

  def test_tr_hash_modify_receiver
    str = S("abc" * 1000)
    other = "\x8F\xA1\xA1".force_encoding("EUC-JP") * 1000
    key = Object.new
    key.define_singleton_method(:to_str) do
      str.replace(other)
      "\xA4\xA2".force_encoding("EUC-JP")
    end
    assert_nil(str.tr!({key => "X"}))
    assert_equal(other, str)
  end

  def test_tr_modify_receiver
    str = S("a" * 10)
    src = Object.new
    src.define_singleton_method(:to_str) do
      str.replace("\u{1F600}")
      "\u009f"
    end
    assert_nil(str.tr!(src, "X"))
    assert_equal("\u{1F600}", str)
  end

  def test_tr_hash_non_ascii_replacement_clears_7bit
    # Non-UTF-8 encodings kept an ASCII-only receiver's cached coderange after
    # a non-ASCII replacement, so the result could be concatenated with UTF-8.
    %w[EUC-JP Shift_JIS Windows-31J GBK].each do |enc|
      a = "あ".encode(enc)
      result = S("abc".encode(enc)).tr("a" => a)
      assert_equal(a + "bc".encode(enc), result)
      assert_not_predicate(result, :ascii_only?, enc)
      assert_raise(Encoding::CompatibilityError, enc) { result + "é" }

      str = S("abc".encode(enc))
      str.tr!("a" => a)
      assert_not_predicate(str, :ascii_only?, enc)
    end
  end

  def test_tr_hash_ascii_result_updates_coderange
    # Replacing/deleting non-ASCII kept a stale VALID coderange, breaking Hash.
    s = S("caf\u00e9").tr("\u00e9" => "e")
    assert_equal(S("cafe"), s)
    assert_predicate(s, :ascii_only?)
    assert_equal("cafe".hash, s.hash)
    assert_equal(1, {"cafe" => 1}[s])

    s_bang = S("caf\u00e9")
    s_bang.tr!("\u00e9" => "e")
    assert_predicate(s_bang, :ascii_only?)
    assert_equal(1, {"cafe" => 1}[s_bang])

    s_simd = S("\u2028<" * 16).tr("\u2028" => "U", "<" => "L")
    assert_equal(S("UL" * 16), s_simd)
    assert_predicate(s_simd, :ascii_only?)
    assert_equal(("UL" * 16).hash, s_simd.hash)

    s_empty = S("\u00e9").tr("\u00e9" => "")
    assert_equal(S(""), s_empty)
    assert_predicate(s_empty, :ascii_only?)

    s_u16_empty = S("a").tr("a" => "".encode("UTF-16BE"))
    assert_equal(S(""), s_u16_empty)
    assert_predicate(s_u16_empty, :ascii_only?)

    %w[EUC-JP Shift_JIS].each do |enc|
      key = "\u3042".encode(enc)
      result = S(key).tr(key => "a".encode(enc))
      assert_predicate(result, :ascii_only?, enc)
    end
  end

  def test_tr_hash_no_match_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", rss: true, samples: 2..100)
    begin;
      str = ("a" * 10_000).encode("UTF-16LE")
      replacements = {"b".encode("UTF-16LE") => "c".encode("UTF-16LE")}
      1_000.times { str.tr!(replacements) }
    end;
  end

  def test_tr!
    a = S("hello")
    b = a.dup
    assert_equal(S("hippo"), a.tr!(S("el"), S("ip")))
    assert_equal(S("hippo"), a)
    assert_equal(S("hello"),b)

    a = S("hello")
    assert_equal(S("*e**o"), a.tr!(S("^aeiou"), S("*")))
    assert_equal(S("*e**o"), a)

    a = S("IBM")
    assert_equal(S("HAL"), a.tr!(S("B-Z"), S("A-Z")))
    assert_equal(S("HAL"), a)

    a = S("ibm")
    assert_nil(a.tr!(S("B-Z"), S("A-Z")))
    assert_equal(S("ibm"), a)

    a = S("abc".force_encoding(Encoding::US_ASCII))
    assert_nil(a.tr!(S("z"), S("\u0101")), '[ruby-core:22326]')
    assert_equal(Encoding::US_ASCII, a.encoding, '[ruby-core:22326]')

    assert_equal(S("XYC"), S("ABC").tr!("A-AB", "XY"))
  end

  def test_tr_s
    assert_equal(S("hypo"), S("hello").tr_s(S("el"), S("yp")))
    assert_equal(S("h*o"),  S("hello").tr_s(S("el"), S("*")))
    assert_equal("a".hash, S("\u0101\u0101").tr_s("\u0101", "a").hash)
    assert_equal(true, S("\u3041\u3041").tr("\u3041", "a").ascii_only?)

    assert_equal(S("XYC"), S("ABC").tr_s("A-AB", "XY"))
  end

  def test_tr_s!
    a = S("hello")
    b = a.dup
    assert_equal(S("hypo"),  a.tr_s!(S("el"), S("yp")))
    assert_equal(S("hypo"),  a)
    assert_equal(S("hello"), b)

    a = S("hello")
    assert_equal(S("h*o"), a.tr_s!(S("el"), S("*")))
    assert_equal(S("h*o"), a)

    assert_equal(S("XYC"), S("ABC").tr_s!("A-AB", "XY"))
  end

  def test_unpack
    a = [S("cat"),  S("wom"), S("x"), S("yy")]
    assert_equal(a, S("catwomx  yy ").unpack(S("A3A3A3A3")))

    assert_equal([S("cat")], S("cat  \000\000").unpack(S("A*")))
    assert_equal([S("cwx"), S("wx"), S("x"), S("yy")],
                   S("cwx  yy ").unpack(S("A3@1A3@2A3A3")))
    assert_equal([S("cat"), S("wom"), S("x\000\000"), S("yy\000")],
                  S("catwomx\000\000yy\000").unpack(S("a3a3a3a3")))
    assert_equal([S("cat \000\000")], S("cat \000\000").unpack(S("a*")))
    assert_equal([S("ca")], S("catdog").unpack(S("a2")))

    assert_equal([S("cat\000\000")],
                  S("cat\000\000\000\000\000dog").unpack(S("a5")))

    assert_equal([S("01100001")], S("\x61").unpack(S("B8")))
    assert_equal([S("01100001")], S("\x61").unpack(S("B*")))
    assert_equal([S("0110000100110111")], S("\x61\x37").unpack(S("B16")))
    assert_equal([S("01100001"), S("00110111")], S("\x61\x37").unpack(S("B8B8")))
    assert_equal([S("0110")], S("\x60").unpack(S("B4")))

    assert_equal([S("01")], S("\x40").unpack(S("B2")))

    assert_equal([S("01100001")], S("\x86").unpack(S("b8")))
    assert_equal([S("01100001")], S("\x86").unpack(S("b*")))

    assert_equal([S("0110000100110111")], S("\x86\xec").unpack(S("b16")))
    assert_equal([S("01100001"), S("00110111")], S("\x86\xec").unpack(S("b8b8")))

    assert_equal([S("0110")], S("\x06").unpack(S("b4")))
    assert_equal([S("01")], S("\x02").unpack(S("b2")))

    assert_equal([ 65, 66, 67 ],  S("ABC").unpack(S("C3")))
    assert_equal([ 255, 66, 67 ], S("\377BC").unpack("C*"))
    assert_equal([ 65, 66, 67 ],  S("ABC").unpack("c3"))
    assert_equal([ -1, 66, 67 ],  S("\377BC").unpack("c*"))


    assert_equal([S("4142"), S("0a"), S("1")], S("AB\n\x10").unpack(S("H4H2H1")))
    assert_equal([S("1424"), S("a0"), S("2")], S("AB\n\x02").unpack(S("h4h2h1")))

    assert_equal([S("abc\002defcat\001"), S(""), S("")],
                 S("abc=02def=\ncat=\n=01=\n").unpack(S("M9M3M4")))

    assert_equal([S("hello\n")], S("aGVsbG8K\n").unpack(S("m")))

    assert_equal([S("hello\nhello\n")], S(",:&5L;&\\*:&5L;&\\*\n").unpack(S("u")))

    assert_equal([0xa9, 0x42, 0x2260], S("\xc2\xa9B\xe2\x89\xa0").unpack(S("U*")))

    # more comprehensive tests are in test_pack.rb
  end

  def test_upcase
    assert_equal(S("HELLO"), S("helLO").upcase)
    assert_equal(S("HELLO"), S("hello").upcase)
    assert_equal(S("HELLO"), S("HELLO").upcase)
    assert_equal(S("ABC HELLO 123"), S("abc HELLO 123").upcase)
    assert_equal(S("H\0""ELLO"), S("H\0""ello").upcase)
    assert_equal(S("\u{10574}"), S("\u{1059B}").upcase)
  end

  def test_upcase!
    a = S("hello")
    b = a.dup
    assert_equal(S("HELLO"), a.upcase!)
    assert_equal(S("HELLO"), a)
    assert_equal(S("hello"), b)

    a = S("HELLO")
    assert_nil(a.upcase!)
    assert_equal(S("HELLO"), a)

    a = S("H\0""ello")
    b = a.dup
    assert_equal(S("H\0""ELLO"), a.upcase!)
    assert_equal(S("H\0""ELLO"), a)
    assert_equal(S("H\0""ello"), b)
  end

  def test_upto
    a     = S("aa")
    start = S("aa")
    count = 0
    assert_equal(S("aa"), a.upto(S("zz")) {|s|
                   assert_equal(start, s)
                   start.succ!
                   count += 1
                   })
    assert_equal(676, count)
  end

  def test_upto_numeric
    a     = S("00")
    start = S("00")
    count = 0
    assert_equal(S("00"), a.upto(S("23")) {|s|
                   assert_equal(start, s, "[ruby-dev:39361]")
                   assert_equal(Encoding::US_ASCII, s.encoding)
                   start.succ!
                   count += 1
                   })
    assert_equal(24, count, "[ruby-dev:39361]")
  end

  def test_upto_nonalnum
    first = S("\u3041")
    last  = S("\u3093")
    count = 0
    assert_equal(first, first.upto(last) {|s|
                   count += 1
                   s.replace(last)
                   })
    assert_equal(83, count, "[ruby-dev:39626]")
  end

  def test_mod_check
    assert_raise(RuntimeError) {
      s = ""
      s.sub!(/\A/) { s.replace "z" * 2000; "zzz" }
    }
  end

  def test_frozen_check
    assert_raise(FrozenError) {
      s = ""
      s.sub!(/\A/) { s.freeze; "zzz" }
    }
  end

  class S2 < String
  end
  def test_str_new4
    return unless @cls == String

    s = (0..54).to_a.join # length = 100
    s2 = S2.new(s[10,90])
    s3 = s2[10,80]
    assert_equal((10..54).to_a.to_a.join, s2)
    assert_equal((15..54).to_a.to_a.join, s3)
  end

  def test_rb_str_new4
    s = S("a" * 100)
    s2 = s[10,90]
    assert_equal("a" * 90, s2)
    s3 = s2[10,80]
    assert_equal("a" * 80, s3)
  end

  class StringLike
    def initialize(str)
      @str = str
    end

    def to_str
      @str
    end
  end

  def test_rb_str_to_str
    assert_equal("ab", S("a") + StringLike.new("b"))
  end

  def test_rb_str_shared_replace
    s = S("a" * 100)
    s.succ!
    assert_equal("a" * 99 + "b", s)
    s = ""
    s.succ!
    assert_equal("", s)
  end

  def test_times
    assert_raise(ArgumentError) { "a" * (-1) }
  end

  def test_splice!
    l = S("1234\n234\n34\n4\n")
    assert_equal(S("1234\n"), l.slice!(/\A.*\n/), "[ruby-dev:31665]")
    assert_equal(S("234\n"), l.slice!(/\A.*\n/), "[ruby-dev:31665]")
    assert_equal(S("34\n"), l.slice!(/\A.*\n/), "[ruby-dev:31665]")
    assert_equal(S("4\n"), l.slice!(/\A.*\n/), "[ruby-dev:31665]")
    assert_nil(l.slice!(/\A.*\n/), "[ruby-dev:31665]")
  end

  def test_times2
    s1 = ''
    100.times {|n|
      s2 = S("a") * n
      assert_equal(s1, s2)
      s1 << 'a'
    }

    assert_raise(ArgumentError) { S("foo") * (-1) }
  end

  def test_respond_to
    o = Object.new
    def o.respond_to?(arg) [:to_str].include?(arg) ? nil : super end
    def o.to_str() "" end
    def o.==(other) "" == other end
    assert_equal(false, S("") == o)
  end

  def test_match_method
    assert_equal("bar", S("foobarbaz").match(/bar/).to_s)

    require "rbconfig/sizeof"
    pos = (2 ** (RbConfig::SIZEOF["rb_len_t"] * 8 - 1) - 1) / 4 + 1
    s = S("abcd".encode(Encoding::UTF_32LE))
    re = Regexp.new("c".encode(Encoding::UTF_32LE))
    assert_nil(s.match(re, pos))
    assert_nil(s.match(re, pos * 2))
    assert_equal(false, s.match?(re, pos))

    o = Class.new(Regexp) {
      def match(x, y, z) = x + y + z
    }.new('foo')
    assert_equal("foobarbaz", S("foo").match(o, "bar", "baz"))
    x = nil
    S("foo").match(o, "bar", "baz") {|y| x = y }
    assert_equal("foobarbaz", x)

    assert_raise(ArgumentError) { S("foo").match }
  end

  def test_match_p_regexp
    /backref/ =~ 'backref'
    # must match here, but not in a separate method, e.g., assert_send,
    # to check if $~ is affected or not.
    assert_equal(true, S("").match?(//))
    assert_equal(true, :abc.match?(/.../))
    assert_equal(true, S('abc').match?(/b/))
    assert_equal(true, S('abc').match?(/b/, 1))
    assert_equal(true, S('abc').match?(/../, 1))
    assert_equal(true, S('abc').match?(/../, -2))
    assert_equal(false, S('abc').match?(/../, -4))
    assert_equal(false, S('abc').match?(/../, 4))
    assert_equal(true, S("\u3042xx").match?(/../, 1))
    assert_equal(false, S("\u3042x").match?(/../, 1))
    assert_equal(true, S('').match?(/\z/))
    assert_equal(true, S('abc').match?(/\z/))
    assert_equal(true, S('Ruby').match?(/R.../))
    assert_equal(false, S('Ruby').match?(/R.../, 1))
    assert_equal(false, S('Ruby').match?(/P.../))
    assert_equal('backref', $&)
  end

  def test_match_p_string
    /backref/ =~ 'backref'
    # must match here, but not in a separate method, e.g., assert_send,
    # to check if $~ is affected or not.
    assert_equal(true, S("").match?(''))
    assert_equal(true, :abc.match?('...'))
    assert_equal(true, S('abc').match?('b'))
    assert_equal(true, S('abc').match?('b', 1))
    assert_equal(true, S('abc').match?('..', 1))
    assert_equal(true, S('abc').match?('..', -2))
    assert_equal(false, S('abc').match?('..', -4))
    assert_equal(false, S('abc').match?('..', 4))
    assert_equal(true, S("\u3042xx").match?('..', 1))
    assert_equal(false, S("\u3042x").match?('..', 1))
    assert_equal(true, S('').match?('\z'))
    assert_equal(true, S('abc').match?('\z'))
    assert_equal(true, S('Ruby').match?('R...'))
    assert_equal(false, S('Ruby').match?('R...', 1))
    assert_equal(false, S('Ruby').match?('P...'))
    assert_equal('backref', $&)
  end

  def test_clear
    s = "foo" * 100
    s.clear
    assert_equal("", s)
  end

  def test_to_s_2
    c = Class.new(String)
    s = c.new
    s.replace("foo")
    assert_equal("foo", s.to_s)
    assert_instance_of(String, s.to_s)
  end

  def test_inspect_nul
    bug8290 = '[ruby-core:54458]'
    s = S("\0") + "12"
    assert_equal '"\u000012"', s.inspect, bug8290
    s = S("\0".b) + "12"
    assert_equal '"\x0012"', s.inspect, bug8290
  end

  def test_inspect_next_line
    bug16842 = '[ruby-core:98231]'
    assert_equal '"\\u0085"', 0x85.chr(Encoding::UTF_8).inspect, bug16842
  end

  def test_partition
    assert_equal(%w(he l lo), S("hello").partition(/l/))
    assert_equal(%w(he l lo), S("hello").partition("l"))
    assert_raise(TypeError) { S("hello").partition(1) }
    def (hyphen = Object.new).to_str; "-"; end
    assert_equal(%w(foo - bar), S("foo-bar").partition(hyphen), '[ruby-core:23540]')

    bug6206 = '[ruby-dev:45441]'
    Encoding.list.each do |enc|
      next unless enc.ascii_compatible?
      s = S("a:".force_encoding(enc))
      assert_equal([enc]*3, s.partition("|").map(&:encoding), bug6206)
    end

    assert_equal(["\u30E6\u30FC\u30B6", "@", "\u30C9\u30E1.\u30A4\u30F3"],
                 S("\u30E6\u30FC\u30B6@\u30C9\u30E1.\u30A4\u30F3").partition(/[@.]/))

    bug = '[ruby-core:82911]'
    hello = S("hello")
    hello.partition("hi").map(&:upcase!)
    assert_equal("hello", hello, bug)

    assert_equal(["", "", "foo"], S("foo").partition(/^=*/))

    assert_equal([S("ab"), S("c"), S("dbce")], S("abcdbce").partition(/b\Kc/))

    s = S("A").force_encoding(Encoding::UTF_16LE)
    sep = S("A\x00").force_encoding(s.encoding)
    assert_equal([s, "", ""], s.partition(sep))
  end

  def test_rpartition
    assert_equal(%w(hel l o), S("hello").rpartition(/l/))
    assert_equal(%w(hel l o), S("hello").rpartition("l"))
    assert_raise(TypeError) { S("hello").rpartition(1) }
    def (hyphen = Object.new).to_str; "-"; end
    assert_equal(%w(foo - bar), S("foo-bar").rpartition(hyphen), '[ruby-core:23540]')

    bug6206 = '[ruby-dev:45441]'
    Encoding.list.each do |enc|
      next unless enc.ascii_compatible?
      s = S("a:".force_encoding(enc))
      assert_equal([enc]*3, s.rpartition("|").map(&:encoding), bug6206)
    end

    bug8138 = '[ruby-dev:47183]'
    assert_equal(["\u30E6\u30FC\u30B6@\u30C9\u30E1", ".", "\u30A4\u30F3"],
      S("\u30E6\u30FC\u30B6@\u30C9\u30E1.\u30A4\u30F3").rpartition(/[@.]/), bug8138)

    bug = '[ruby-core:82911]'
    hello = "hello"
    hello.rpartition("hi").map(&:upcase!)
    assert_equal("hello", hello, bug)

    assert_equal([S("abcdb"), S("c"), S("e")], S("abcdbce").rpartition(/b\Kc/))

    s = S("A").force_encoding(Encoding::UTF_16LE)
    sep = S("A\x00").force_encoding(s.encoding)
    assert_equal(["", "", s], s.rpartition(sep))
  end

  def test_rpartition_string_modified
    str = S("héllo" * 1000)
    replacement = S("hé")
    obj = Object.new
    obj.define_singleton_method(:to_str) do
      str.replace(replacement)
      "-"
    end
    assert_equal([S(""), S(""), replacement], str.rpartition(obj))
  end

  def test_rs
    return unless @cls == String

    begin
      rs = $/
      assert_deprecated_warning(/non-nil '\$\/'/) { $/ = "" }
      assert_raise(TypeError) { $/ = 1 }
    ensure
      EnvUtil.suppress_warning { $/ = rs }
    end
    name = "\u{5206 884c}"
    assert_separately([], "#{<<~"do;"}\n#{<<~"end;"}")
    do;
      alias $#{name} $/
      assert_deprecated_warning(/\\$#{name}/) { $#{name} = "" }
      assert_raise_with_message(TypeError, /\\$#{name}/) { $#{name} = 1 }
    end;
  end

  def test_to_id
    c = Class.new
    c.class_eval do
      def initialize
        @foo = :foo
      end
    end

    assert_raise(TypeError) do
      c.class_eval { attr 1 }
    end

    o = Object.new
    def o.to_str; :foo; end
    assert_raise(TypeError) do
      c.class_eval { attr 1 }
    end

    class << o;remove_method :to_str;end
    def o.to_str; "foo"; end
    assert_nothing_raised do
      c.class_eval { attr o }
    end
    assert_equal(:foo, c.new.foo)
  end

  def test_gsub_enumerator
    e = S("abc").gsub(/./)
    assert_equal("a", e.next, "[ruby-dev:34828]")
    assert_equal("b", e.next)
    assert_equal("c", e.next)
  end

  def test_clear_nonasciicompat
    assert_equal("", S("\u3042".encode("ISO-2022-JP")).clear)
  end

  def test_try_convert
    assert_equal(nil, @cls.try_convert(1))
    assert_equal("foo", @cls.try_convert("foo"))
  end

  def test_substr_negative_begin
    assert_equal("\u3042", ("\u3042" * 100)[-1])
  end

  def test_compare_different_encoding_string
    s1 = S("\xff".force_encoding("UTF-8"))
    s2 = S("\xff".force_encoding("ISO-2022-JP"))
    assert_equal([-1, 1], [s1 <=> s2, s2 <=> s1].sort)

    s3 = S("あ".force_encoding("UTF-16LE"))
    s4 = S("a".force_encoding("IBM437"))
    assert_equal([-1, 1], [s3 <=> s4, s4 <=> s3].sort)
  end

  def test_casecmp
    assert_equal(0, S("FoO").casecmp("fOO"))
    assert_equal(1, S("FoO").casecmp("BaR"))
    assert_equal(-1, S("foo").casecmp("FOOBAR"))
    assert_equal(-1, S("baR").casecmp("FoO"))
    assert_equal(1, S("\u3042B").casecmp("\u3042a"))
    assert_equal(-1, S("foo").casecmp("foo\0"))
    assert_equal(1,  S("FOOBAR").casecmp("foo"))
    assert_equal(0, S("foo\0bar").casecmp("FOO\0BAR"))

    assert_nil(S("foo").casecmp(:foo))
    assert_nil(S("foo").casecmp(Object.new))

    assert_nil(S("foo").casecmp(0))
    assert_nil(S("foo").casecmp(5.00))

    o = Object.new
    def o.to_str; "fOO"; end
    assert_equal(0, S("FoO").casecmp(o))

    assert_equal(0, S("#" * 128 + "A" * 256 + "b").casecmp("#" * 128 + "a" * 256 + "B"))
    assert_equal(0, S("a" * 256 + "B").casecmp("A" * 256 + "b"))

    assert_equal(-1, S("@").casecmp("`"))
    assert_equal(0, S("hello\u00E9X").casecmp("HELLO\u00E9x"))

    s1 = S("\xff".force_encoding("UTF-8"))
    s2 = S("\xff".force_encoding("ISO-2022-JP"))
    assert_nil(s1.casecmp(s2))
  end

  def test_casecmp?
    assert_equal(true, S('FoO').casecmp?('fOO'))
    assert_equal(false, S('FoO').casecmp?('BaR'))
    assert_equal(false, S('baR').casecmp?('FoO'))
    assert_equal(true, S('äöü').casecmp?('ÄÖÜ'))
    assert_equal(false, S("foo").casecmp?("foo\0"))

    assert_nil(S("foo").casecmp?(:foo))
    assert_nil(S("foo").casecmp?(Object.new))

    assert_nil(S("foo").casecmp(0))
    assert_nil(S("foo").casecmp(5.00))

    o = Object.new
    def o.to_str; "fOO"; end
    assert_equal(true, S("FoO").casecmp?(o))

    s1 = S("\xff".force_encoding("UTF-8"))
    s2 = S("\xff".force_encoding("ISO-2022-JP"))
    assert_nil(s1.casecmp?(s2))
  end

  def test_upcase2
    assert_equal("\u3042AB", S("\u3042aB").upcase)
  end

  def test_downcase2
    assert_equal("\u3042ab", S("\u3042aB").downcase)
  end

  def test_rstrip
    assert_equal("  hello", S("  hello  ").rstrip)
    assert_equal("\u3042", S("\u3042   ").rstrip)
    assert_equal("\u3042", S("\u3042\u0000").rstrip)
    assert_raise(Encoding::CompatibilityError) { S("\u3042".encode("ISO-2022-JP")).rstrip }
  end

  def test_rstrip_bang
    s1 = S("  hello  ")
    assert_equal("  hello", s1.rstrip!)
    assert_equal("  hello", s1)

    s2 = S("\u3042  ")
    assert_equal("\u3042", s2.rstrip!)
    assert_equal("\u3042", s2)

    s3 = S("  \u3042")
    assert_equal(nil, s3.rstrip!)
    assert_equal("  \u3042", s3)

    s4 = S("\u3042")
    assert_equal(nil, s4.rstrip!)
    assert_equal("\u3042", s4)

    s5 = S("\u3042\u0000")
    assert_equal("\u3042", s5.rstrip!)
    assert_equal("\u3042", s5)

    assert_raise(Encoding::CompatibilityError) { S("\u3042".encode("ISO-2022-JP")).rstrip! }
    assert_raise(Encoding::CompatibilityError) { S("abc \x80 ".force_encoding('UTF-8')).rstrip! }
    assert_raise(Encoding::CompatibilityError) { S("abc\x80 ".force_encoding('UTF-8')).rstrip! }
    assert_raise(Encoding::CompatibilityError) { S("abc \x80".force_encoding('UTF-8')).rstrip! }
    assert_raise(Encoding::CompatibilityError) { S("\x80".force_encoding('UTF-8')).rstrip! }
    assert_raise(Encoding::CompatibilityError) { S(" \x80 ".force_encoding('UTF-8')).rstrip! }
  end

  def test_lstrip
    assert_equal("hello  ", S("  hello  ").lstrip)
    assert_equal("\u3042", S("   \u3042").lstrip)
    assert_equal("hello  ", S("\x00hello  ").lstrip)
  end

  def test_lstrip_bang
    s1 = S("  hello  ")
    assert_equal("hello  ", s1.lstrip!)
    assert_equal("hello  ", s1)

    s2 = S("\u3042  ")
    assert_equal(nil, s2.lstrip!)
    assert_equal("\u3042  ", s2)

    s3 = S("  \u3042")
    assert_equal("\u3042", s3.lstrip!)
    assert_equal("\u3042", s3)

    s4 = S("\u3042")
    assert_equal(nil, s4.lstrip!)
    assert_equal("\u3042", s4)

    s5 = S("\u0000\u3042")
    assert_equal("\u3042", s5.lstrip!)
    assert_equal("\u3042", s5)
  end

  def test_delete_prefix_type_error
    assert_raise(TypeError) { S('hello').delete_prefix(nil) }
    assert_raise(TypeError) { S('hello').delete_prefix(1) }
    assert_raise(TypeError) { S('hello').delete_prefix(/hel/) }
  end

  def test_delete_prefix
    s = S("hello")
    assert_equal("lo", s.delete_prefix('hel'))
    assert_equal("hello", s)

    s = S("hello")
    assert_equal("hello", s.delete_prefix('lo'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{306b 3061 306f}", s.delete_prefix("\u{3053 3093}"))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b 3061 306f}", s.delete_prefix('hel'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal("hello", s.delete_prefix("\u{3053 3093}"))
    assert_equal("hello", s)
  end

  def test_delete_prefix_broken_encoding
    s = S("\xe3\x81\x82")
    assert_equal("\xe3\x81\x82", s.delete_prefix("\xe3"))
    assert_equal("\xe3\x81\x82", s)

    s = S("\x95\x5c").force_encoding("Shift_JIS")
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s.delete_prefix("\x95"))
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s)

    assert_equal("\xFE", S("\xFF\xFE").delete_prefix("\xFF"))
    assert_equal("\xBE", S("hello\xBE").delete_prefix("hello"))
    assert_equal("\xBE", S("\xFFhello\xBE").delete_prefix("\xFFhello"))
  end

  def test_delete_prefix_clear_coderange
    s = S("\u{3053 3093}hello")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.delete_prefix("\u{3053 3093}"), :ascii_only?)
  end

  def test_delete_prefix_argument_conversion
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("bba", s.delete_prefix(klass.new))
    assert_equal("abba", s)
  end

  def test_delete_prefix_bang_type_error
    assert_raise(TypeError) { S('hello').delete_prefix!(nil) }
    assert_raise(TypeError) { S('hello').delete_prefix!(1) }
    assert_raise(TypeError) { S('hello').delete_prefix!(/hel/) }
  end

  def test_delete_prefix_bang
    s = S("hello")
    assert_equal("lo", s.delete_prefix!('hel'))
    assert_equal("lo", s)

    s = S("hello")
    assert_equal(nil, s.delete_prefix!('lo'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{306b 3061 306f}", s.delete_prefix!("\u{3053 3093}"))
    assert_equal("\u{306b 3061 306f}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal(nil, s.delete_prefix!('hel'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal(nil, s.delete_prefix!("\u{3053 3093}"))
    assert_equal("hello", s)
  end

  def test_delete_prefix_bang_broken_encoding
    s = S("\xe3\x81\x82")
    assert_equal(nil, s.delete_prefix!("\xe3"))
    assert_equal("\xe3\x81\x82", s)

    s = S("\xFF\xFE")
    assert_equal("\xFE", s.delete_prefix!("\xFF"))
    assert_equal("\xFE", s)
  end

  def test_delete_prefix_bang_clear_coderange
    s = S("\u{3053 3093}hello")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.delete_prefix!("\u{3053 3093}"), :ascii_only?)
  end

  def test_delete_prefix_bang_argument_conversion
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("bba", s.delete_prefix!(klass.new))
    assert_equal("bba", s)
  end

  def test_delete_prefix_bang_frozen_error
    s = S("ax").freeze
    assert_raise_with_message(FrozenError, /frozen/) {s.delete_prefix!("a")}

    s = S("ax")
    o = Struct.new(:s).new(s)
    def o.to_str
      s.freeze
      "a"
    end
    assert_raise_with_message(FrozenError, /frozen/) {s.delete_prefix!(o)}
  end

  def test_delete_suffix_type_error
    assert_raise(TypeError) { S('hello').delete_suffix(nil) }
    assert_raise(TypeError) { S('hello').delete_suffix(1) }
    assert_raise(TypeError) { S('hello').delete_suffix(/hel/) }
  end

  def test_delete_suffix
    s = S("hello")
    assert_equal("hel", s.delete_suffix('lo'))
    assert_equal("hello", s)

    s = S("hello")
    assert_equal("hello", s.delete_suffix('he'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b}", s.delete_suffix("\u{3061 306f}"))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b 3061 306f}", s.delete_suffix('lo'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal("hello", s.delete_suffix("\u{3061 306f}"))
    assert_equal("hello", s)
  end

  def test_delete_suffix_broken_encoding
    s = S("\xe3\x81\x82")
    assert_equal("\xe3\x81\x82", s.delete_suffix("\x82"))
    assert_equal("\xe3\x81\x82", s)
  end

  def test_delete_suffix_clear_coderange
    s = S("hello\u{3053 3093}")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.delete_suffix("\u{3053 3093}"), :ascii_only?)
  end

  def test_delete_suffix_argument_conversion
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("abb", s.delete_suffix(klass.new))
    assert_equal("abba", s)
  end

  def test_delete_suffix_newline
    # chomp removes any of "\n", "\r\n", "\r" when "\n" is specified,
    # but delete_suffix does not
    s = "foo\n"
    assert_equal("foo", s.delete_suffix("\n"))
    s = "foo\r\n"
    assert_equal("foo\r", s.delete_suffix("\n"))
    s = "foo\r"
    assert_equal("foo\r", s.delete_suffix("\n"))
  end

  def test_delete_suffix_bang_type_error
    assert_raise(TypeError) { S('hello').delete_suffix!(nil) }
    assert_raise(TypeError) { S('hello').delete_suffix!(1) }
    assert_raise(TypeError) { S('hello').delete_suffix!(/hel/) }
  end

  def test_delete_suffix_bang_frozen_error
    s = S("hello").freeze
    assert_raise_with_message(FrozenError, /frozen/) {s.delete_suffix!('lo')}

    s = S("ax")
    o = Struct.new(:s).new(s)
    def o.to_str
      s.freeze
      "x"
    end
    assert_raise_with_message(FrozenError, /frozen/) {s.delete_suffix!(o)}
  end

  def test_delete_suffix_bang
    s = S("hello")
    assert_equal("hel", s.delete_suffix!('lo'))
    assert_equal("hel", s)

    s = S("hello")
    assert_equal(nil, s.delete_suffix!('he'))
    assert_equal("hello", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal("\u{3053 3093 306b}", s.delete_suffix!("\u{3061 306f}"))
    assert_equal("\u{3053 3093 306b}", s)

    s = S("\u{3053 3093 306b 3061 306f}")
    assert_equal(nil, s.delete_suffix!('lo'))
    assert_equal("\u{3053 3093 306b 3061 306f}", s)

    s = S("hello")
    assert_equal(nil, s.delete_suffix!("\u{3061 306f}"))
    assert_equal("hello", s)
  end

  def test_delete_suffix_bang_broken_encoding
    s = S("\xe3\x81\x82")
    assert_equal(nil, s.delete_suffix!("\x82"))
    assert_equal("\xe3\x81\x82", s)

    s = S("\x95\x5c").force_encoding("Shift_JIS")
    assert_equal(nil, s.delete_suffix!("\x5c"))
    assert_equal("\x95\x5c".force_encoding("Shift_JIS"), s)
  end

  def test_delete_suffix_bang_clear_coderange
    s = S("hello\u{3053 3093}")
    assert_not_predicate(s, :ascii_only?)
    assert_predicate(s.delete_suffix!("\u{3053 3093}"), :ascii_only?)
  end

  def test_delete_suffix_bang_argument_conversion
    klass = Class.new { def to_str; 'a'; end }
    s = S("abba")
    assert_equal("abb", s.delete_suffix!(klass.new))
    assert_equal("abb", s)
  end

  def test_delete_suffix_bang_newline
    # chomp removes any of "\n", "\r\n", "\r" when "\n" is specified,
    # but delete_suffix does not
    s = "foo\n"
    assert_equal("foo", s.delete_suffix!("\n"))
    s = "foo\r\n"
    assert_equal("foo\r", s.delete_suffix!("\n"))
    s = "foo\r"
    assert_equal(nil, s.delete_suffix!("\n"))
  end

=begin
  def test_symbol_table_overflow
    assert_in_out_err([], <<-INPUT, [], /symbol table overflow \(symbol [a-z]{8}\) \(RuntimeError\)/)
      ("aaaaaaaa".."zzzzzzzz").each {|s| s.to_sym }
    INPUT
  end
=end

  def test_nesting_shared
    a = ('a' * 24).encode(Encoding::ASCII).gsub('x', '')
    hash = {}
    hash[a] = true
    assert_equal(('a' * 24), a)
    4.times { GC.start }
    assert_equal(('a' * 24), a, '[Bug #15792]')
  end

  def test_nesting_shared_b
    a = ('j' * 24).b.b
    eval('', binding, a)
    assert_equal(('j' * 24), a)
    4.times { GC.start }
    assert_equal(('j' * 24), a, '[Bug #15934]')
  end

  def test_shared_force_encoding
    s = S("\u{3066}\u{3059}\u{3068}").gsub(//, '')
    h = {}
    h[s] = nil
    k = h.keys[0]
    assert_equal(s, k, '[ruby-dev:39068]')
    assert_equal(Encoding::UTF_8, k.encoding, '[ruby-dev:39068]')
    s.dup.force_encoding(Encoding::ASCII_8BIT).gsub(//, '')
    k = h.keys[0]
    assert_equal(s, k, '[ruby-dev:39068]')
    assert_equal(Encoding::UTF_8, k.encoding, '[ruby-dev:39068]')
  end

  def test_ascii_incomat_inspect
    bug4081 = '[ruby-core:33283]'
    WIDE_ENCODINGS.each do |e|
      assert_equal('"abc"', S("abc".encode(e)).inspect)
      assert_equal('"\\u3042\\u3044\\u3046"', S("\u3042\u3044\u3046".encode(e)).inspect)
      assert_equal('"ab\\"c"', S("ab\"c".encode(e)).inspect, bug4081)
    end

    EnvUtil.with_default_external(Encoding::US_ASCII) do
      i = S("abc\"\\".force_encoding("utf-8")).inspect

      assert_equal('"abc\\"\\\\"', i, bug4081)
    end
  end

  def test_dummy_inspect
    assert_equal('"\e\x24\x42\x22\x4C\x22\x68\e\x28\x42"',
                 S("\u{ffe2}\u{2235}".encode("cp50220")).inspect)
  end

  def test_prepend
    assert_equal(S("hello world!"), S("!").prepend("hello ", "world"))
    b = S("ue")
    assert_equal(S("ueueue"), b.prepend(b, b))

    foo = Object.new
    def foo.to_str
      "b"
    end
    assert_equal(S("ba"), S("a").prepend(foo))

    a = S("world")
    b = S("hello ")
    a.prepend(b)
    assert_equal(S("hello world"), a)
    assert_equal(S("hello "), b)
  end

  def u(str)
    str.force_encoding(Encoding::UTF_8)
  end

  def test_byteslice
    assert_equal("h", S("hello").byteslice(0))
    assert_equal(nil, S("hello").byteslice(5))
    assert_equal("o", S("hello").byteslice(-1))
    assert_equal(nil, S("hello").byteslice(-6))

    assert_equal("", S("hello").byteslice(0, 0))
    assert_equal("hello", S("hello").byteslice(0, 6))
    assert_equal("hello", S("hello").byteslice(0, 6))
    assert_equal("", S("hello").byteslice(5, 1))
    assert_equal("o", S("hello").byteslice(-1, 6))
    assert_equal(nil, S("hello").byteslice(-6, 1))
    assert_equal(nil, S("hello").byteslice(0, -1))

    assert_equal("h", S("hello").byteslice(0..0))
    assert_equal("", S("hello").byteslice(5..0))
    assert_equal("o", S("hello").byteslice(4..5))
    assert_equal(nil, S("hello").byteslice(6..0))
    assert_equal("", S("hello").byteslice(-1..0))
    assert_equal("llo", S("hello").byteslice(-3..5))

    assert_equal(u("\x81"), S("\u3042").byteslice(1))
    assert_equal(u("\x81\x82"), S("\u3042").byteslice(1, 2))
    assert_equal(u("\x81\x82"), S("\u3042").byteslice(1..2))

    assert_equal(u("\x82")+("\u3042"*9), S("\u3042"*10).byteslice(2, 28))

    assert_equal("\xE3", S("こんにちは").byteslice(0))
    assert_equal("こんにちは", S("こんにちは").byteslice(0, 15))
    assert_equal("こ", S("こんにちは").byteslice(0, 3))
    assert_equal("は", S("こんにちは").byteslice(12, 15))

    bug7954 = '[ruby-dev:47108]'
    assert_equal(false, S("\u3042").byteslice(0, 2).valid_encoding?, bug7954)
    assert_equal(false, ("\u3042"*10).byteslice(0, 20).valid_encoding?, bug7954)
  end

  def test_shared_middle_string_terminator
    ten = "0123456789"
    hundred = ten * 10
    str = "#{hundred}\0#{hundred}".freeze

    require 'objspace'

    substr = str.byteslice(0, hundred.bytesize)
    assert_equal hundred, substr
    assert_include ObjectSpace.dump(substr), ' "shared":true,'

    # Larger terminator
    substr.force_encoding(Encoding::UTF_16BE)
    assert_equal hundred.dup.force_encoding(Encoding::UTF_16BE), substr
    refute_includes ObjectSpace.dump(substr), ' "shared":true,'

    substr = str.byteslice(0, hundred.bytesize + 1)
    assert_equal hundred + "\0", substr
    refute_includes ObjectSpace.dump(substr), ' "shared":true,'
  end

  # [Bug #22528]
  def test_append_wide_to_empty_string
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |enc|
      s = ("a" * 1000).encode(enc)
      assert_equal(s, String.new(capacity: s.bytesize, encoding: "UTF-8") << s)
      a = "".force_encoding("US-ASCII")
      assert_equal(s, eval(%{# coding: us-ascii\n"\#{a}\#{s}"}))
    end
  end

  def test_substring_embed
    str = "a" * 448

    require 'objspace'

    # 128 and 320 sit either side of STR_COPY_MAX_EMBED_SIZE in string.c, which
    # the copy has to fit in along with the header and the terminator
    substr = str.byteslice(320, 128)
    assert_equal "a" * 128, substr
    assert_include ObjectSpace.dump(substr), ' "embedded":true,'

    substr = str.byteslice(128, 320)
    assert_equal "a" * 320, substr
    assert_include ObjectSpace.dump(substr), ' "shared":true,'

    # A frozen source is a shared root itself, so the same substring is shared
    substr = str.freeze.byteslice(320, 128)
    assert_equal "a" * 128, substr
    assert_include ObjectSpace.dump(substr), ' "shared":true,'
  end

  def test_unknown_string_option
    str = nil
    assert_nothing_raised(SyntaxError) do
      eval(%{
        str = begin"hello"end
      })
    end
    assert_equal "hello", str
  end

  def test_eq_tilde_can_be_overridden
    return unless @cls == String

    assert_separately([], <<-RUBY)
      class String
        undef =~
        def =~(str)
          "foo"
        end
      end

      assert_equal("foo", "" =~ //)
    RUBY
  end

  class Bug9581 < String
    def =~ re; :foo end
  end

  def test_regexp_match_subclass
    s = Bug9581.new(S("abc"))
    r = /abc/
    assert_equal(:foo, s =~ r)
    assert_equal(:foo, s.send(:=~, r))
    assert_equal(:foo, s.send(:=~, /abc/))
    assert_equal(:foo, s =~ /abc/, "should not use optimized instruction")
  end

  def test_LSHIFT_neary_long_max
    return unless @cls == String

    assert_ruby_status([], <<-'end;', '[ruby-core:61886] [Bug #9709]', timeout: 20)
      begin
        a = "a" * 0x4000_0000
        a << "a" * 0x1_0000
      rescue NoMemoryError
      end
    end;
  end if [0].pack("l!").bytesize < [nil].pack("p").bytesize
  # enable only when string size range is smaller than memory space

  def test_uplus_minus
    return unless @cls == String

    str = "foo"
    assert_not_predicate(str, :frozen?)
    assert_not_predicate(+str, :frozen?)
    assert_predicate(-str, :frozen?)

    assert_same(str, +str)
    assert_not_same(str, -str)

    require 'objspace'

    str = "test_uplus_minus_str".freeze
    assert_include ObjectSpace.dump(str), '"fstring":true'

    assert_predicate(str, :frozen?)
    assert_not_predicate(+str, :frozen?)
    assert_predicate(-str, :frozen?)

    assert_not_same(str, +str)
    assert_same(str, -str)

    bar = -%w(test uplus minus str).join('_')
    assert_same(str, bar, "uminus deduplicates [Feature #13077] str: #{ObjectSpace.dump(str)} bar: #{ObjectSpace.dump(bar)}")
  end

  def test_uminus_dedup_in_place
    dynamic = "this string is unique and frozen #{rand}".freeze
    assert_same dynamic, -dynamic
    assert_same dynamic, -dynamic.dup
  end

  def test_uminus_frozen
    return unless @cls == String

    # embedded
    str1 = ("foobar" * 3).freeze
    str2 = ("foobar" * 3).freeze
    assert_not_same str1, str2
    assert_same str1, -str1
    assert_same str1, -str2

    # regular
    str1 = ("foobar" * 4).freeze
    str2 = ("foobar" * 4).freeze
    assert_not_same str1, str2
    assert_same str1, -str1
    assert_same str1, -str2
  end

  def test_uminus_no_freeze_not_bare
    str = S("foo")
    assert_instance_of(@cls, -str)
    assert_equal(false, str.frozen?)

    str = S("foo")
    str.instance_variable_set(:@iv, 1)
    assert_instance_of(@cls, -str)
    assert_equal(false, str.frozen?)
    assert_equal(1, str.instance_variable_get(:@iv))

    str = S("foo")
    assert_instance_of(@cls, -str)
    assert_equal(false, str.frozen?)
  end

  def test_uminus_no_embed_gc
    pad = "a"*2048
    File.open(IO::NULL, "w") do |dev_null|
      ("aa".."zz").each do |c|
        fstr = -(c + pad).freeze
        dev_null.write(fstr)
      end
    end
    GC.start
  end

  def test_uminus_during_iteration
    return unless @cls == String

    assert_separately([], <<~'RUBY')
      sub = Class.new(String)
      i = 0
      %i[each_char each_codepoint each_grapheme_cluster].product(%i[subclass ivar shared]) do |meth, kind|
        ch = (0x3041 + (i += 1)).chr(Encoding::UTF_8)
        body = ch * 100_000
        case kind
        when :subclass then body.dup.dedup; s = sub.new("") << body
        when :ivar then body.dup.dedup; s = "".dup << body; s.instance_variable_set(:@a, 1)
        when :shared then s = ("x" + body)[1..]
        end
        s.freeze
        expected = meth == :each_codepoint ? ch.ord : ch
        n = 0
        junk = nil
        s.__send__(meth) do |c|
          if n == 0
            s.dedup
            GC.start
            junk = Array.new(10) { "x" * body.bytesize }
          end
          break unless c == expected
          n += 1
        end
        assert_equal(100_000, n, "#{meth} #{kind}")
        assert_equal(10, junk.size)
      end
    RUBY
  end

  def test_ord
    assert_equal(97, S("a").ord)
    assert_equal(97, S("abc").ord)
    assert_equal(0x3042, S("\u3042\u3043").ord)
    assert_raise(ArgumentError) { S("").ord }
  end

  def test_chr
    assert_equal("a", S("abcde").chr)
    assert_equal("a", S("a").chr)
    assert_equal("\u3042", S("\u3042\u3043").chr)
    assert_equal('', S('').chr)
  end

  def test_substr_code_range
    data = S("\xff" + "a"*200)
    assert_not_predicate(data, :valid_encoding?)
    assert_predicate(data[100..-1], :valid_encoding?)
  end

  def test_byteindex
    assert_byteindex(0, S("hello"), ?h)
    assert_byteindex(1, S("hello"), S("ell"))
    assert_byteindex(2, S("hello"), /ll./)

    assert_byteindex(3, S("hello"), ?l, 3)
    assert_byteindex(3, S("hello"), S("l"), 3)
    assert_byteindex(3, S("hello"), /l./, 3)

    assert_byteindex(nil, S("hello"), ?z, 3)
    assert_byteindex(nil, S("hello"), S("z"), 3)
    assert_byteindex(nil, S("hello"), /z./, 3)

    assert_byteindex(nil, S("hello"), ?z)
    assert_byteindex(nil, S("hello"), S("z"))
    assert_byteindex(nil, S("hello"), /z./)

    assert_byteindex(0, S(""), S(""))
    assert_byteindex(0, S(""), //)
    assert_byteindex(nil, S(""), S("hello"))
    assert_byteindex(nil, S(""), /hello/)
    assert_byteindex(0, S("hello"), S(""))
    assert_byteindex(0, S("hello"), //)

    s = S("long") * 1000 << "x"
    assert_byteindex(nil, s, S("y"))
    assert_byteindex(4 * 1000, s, S("x"))
    s << "yx"
    assert_byteindex(4 * 1000, s, S("x"))
    assert_byteindex(4 * 1000, s, S("xyx"))

    o = Object.new
    def o.to_str; "bar"; end
    assert_byteindex(3, S("foobarbarbaz"), o)
    assert_raise(TypeError) { S("foo").byteindex(Object.new) }

    assert_byteindex(nil, S("foo"), //, -100)
    assert_byteindex(nil, S("foo"), //, -4)

    assert_byteindex(2, S("abcdbce"), /b\Kc/)

    assert_byteindex(0, S("こんにちは"), ?こ)
    assert_byteindex(3, S("こんにちは"), S("んにち"))
    assert_byteindex(6, S("こんにちは"), /にち./)

    assert_byteindex(0, S("にんにちは"), ?に, 0)
    assert_raise(IndexError) { S("にんにちは").byteindex(?に, 1) }
    assert_raise(IndexError) { S("にんにちは").byteindex(?に, 5) }
    assert_byteindex(6, S("にんにちは"), ?に, 6)
    assert_byteindex(6, S("にんにちは"), S("に"), 6)
    assert_byteindex(6, S("にんにちは"), /に./, 6)
    assert_raise(IndexError) { S("にんにちは").byteindex(?に, 7) }

    s = S("foobarbarbaz")
    assert !1000.times.any? {s.byteindex("", 100_000_000)}
  end

  def test_byteindex_modify_source
    s = S("héllo" * 1000)
    obj = Object.new
    obj.define_singleton_method(:to_int) do
      s.replace("é" * 50)
      4500
    end
    assert_nil(s.byteindex("l", obj))
  end

  def test_byterindex
    assert_byterindex(3, S("hello"), ?l)
    assert_byterindex(6, S("ell, hello"), S("ell"))
    assert_byterindex(7, S("ell, hello"), /ll./)

    assert_byterindex(3, S("hello,lo"), ?l, 3)
    assert_byterindex(3, S("hello,lo"), S("l"), 3)
    assert_byterindex(3, S("hello,lo"), /l./, 3)

    assert_byterindex(nil, S("hello"), ?z,     3)
    assert_byterindex(nil, S("hello"), S("z"), 3)
    assert_byterindex(nil, S("hello"), /z./,   3)

    assert_byterindex(nil, S("hello"), ?z)
    assert_byterindex(nil, S("hello"), S("z"))
    assert_byterindex(nil, S("hello"), /z./)

    assert_byterindex(5, S("hello"), S(""))
    assert_byterindex(5, S("hello"), S(""), 5)
    assert_byterindex(4, S("hello"), S(""), 4)
    assert_byterindex(0, S("hello"), S(""), 0)

    o = Object.new
    def o.to_str; "bar"; end
    assert_byterindex(6, S("foobarbarbaz"), o)
    assert_raise(TypeError) { S("foo").byterindex(Object.new) }

    assert_byterindex(nil, S("foo"), //, -100)

    m = assert_byterindex(3, S("foo"), //)
    assert_equal([3, 3], m.offset(0))
    assert_byterindex(3, S("foo"), //, 4)

    assert_byterindex(5, S("abcdbce"), /b\Kc/)

    assert_byterindex(6, S("こんにちは"), ?に)
    assert_byterindex(18, S("にちは、こんにちは"), S("にちは"))
    assert_byterindex(18, S("にちは、こんにちは"), /にち./)

    assert_raise(IndexError) { S("にちは、こんにちは").byterindex(S("にちは"), 19) }
    assert_raise(IndexError) { S("にちは、こんにちは").byterindex(S("にちは"), -2) }
    assert_byterindex(18, S("にちは、こんにちは"), S("にちは"), 18)
    assert_byterindex(18, S("にちは、こんにちは"), S("にちは"), -3)
    assert_raise(IndexError) { S("にちは、こんにちは").byterindex(S("にちは"), 17) }
    assert_raise(IndexError) { S("にちは、こんにちは").byterindex(S("にちは"), -4) }
    assert_raise(IndexError) { S("にちは、こんにちは").byterindex(S("にちは"), 1) }
    assert_byterindex(0, S("にちは、こんにちは"), S("にちは"), 0)

    assert_byterindex(0, S("こんにちは"), S("こんにちは"))
    assert_byterindex(nil, S("こんにち"), S("こんにちは"))
    assert_byterindex(nil, S("こ"), S("こんにちは"))
    assert_byterindex(nil, S(""), S("こんにちは"))
  end

  def test_byterindex_modify_source
    s = S("héllo" * 1000)
    obj = Object.new
    obj.define_singleton_method(:to_int) do
      s.replace("é" * 50)
      4500
    end
    assert_nil(s.byterindex("l", obj))
  end

  def test_bytesplice
    assert_bytesplice_raise(IndexError, S("hello"), -6, 0, "bye")
    assert_bytesplice_result("byehello", S("hello"), -5, 0, "bye")
    assert_bytesplice_result("byehello", S("hello"), 0, 0, "bye")
    assert_bytesplice_result("byeello", S("hello"), 0, 1, "bye")
    assert_bytesplice_result("bye", S("hello"), 0, 5, "bye")
    assert_bytesplice_result("bye", S("hello"), 0, 6, "bye")

    assert_bytesplice_raise(IndexError, S("hello"), -5, 0, "bye", -4, 0)
    assert_bytesplice_result("byehello", S("hello"), 0, 0, "bye", 0, 3)
    assert_bytesplice_result("yehello", S("hello"), 0, 0, "bye", 1, 3)
    assert_bytesplice_result("yehello", S("hello"), 0, 0, "bye", 1, 2)
    assert_bytesplice_result("ehello", S("hello"), 0, 0, "bye", 2, 1)
    assert_bytesplice_result("hello", S("hello"), 0, 0, "bye", 3, 0)
    assert_bytesplice_result("hello", s = S("hello"), 0, 5, s, 0, 5)
    assert_bytesplice_result("elloo", s = S("hello"), 0, 4, s, 1, 4)
    assert_bytesplice_result("llolo", s = S("hello"), 0, 3, s, 2, 3)
    assert_bytesplice_result("lollo", s = S("hello"), 0, 2, s, 3, 2)
    assert_bytesplice_result("oello", s = S("hello"), 0, 1, s, 4, 1)
    assert_bytesplice_result("hhell", s = S("hello"), 1, 4, s, 0, 4)
    assert_bytesplice_result("hehel", s = S("hello"), 2, 3, s, 0, 3)
    assert_bytesplice_result("helhe", s = S("hello"), 3, 2, s, 0, 2)
    assert_bytesplice_result("hellh", s = S("hello"), 4, 1, s, 0, 1)

    assert_bytesplice_raise(RangeError, S("hello"), -6...-6, "bye")
    assert_bytesplice_result("byehello", S("hello"), -5...-5, "bye")
    assert_bytesplice_result("byehello", S("hello"), 0...0, "bye")
    assert_bytesplice_result("byeello", S("hello"), 0..0, "bye")
    assert_bytesplice_result("byeello", S("hello"), 0...1, "bye")
    assert_bytesplice_result("byello", S("hello"), 0..1, "bye")
    assert_bytesplice_result("bye", S("hello"), 0..-1, "bye")
    assert_bytesplice_result("bye", S("hello"), 0...5, "bye")
    assert_bytesplice_result("bye", S("hello"), 0...6, "bye")
    assert_bytesplice_result("llolo", s = S("hello"), 0..2, s, 2..4)

    assert_bytesplice_raise(RangeError, S("hello"), -5...-5, "bye", -6...-6)
    assert_bytesplice_result("byehello", S("hello"), -5...-5, "bye", 0..-1)
    assert_bytesplice_result("byehello", S("hello"), 0...0, "bye", 0..-1)
    assert_bytesplice_result("bhello", S("hello"), 0...0, "bye", 0..0)
    assert_bytesplice_result("byhello", S("hello"), 0...0, "bye", 0..1)
    assert_bytesplice_result("byehello", S("hello"), 0...0, "bye", 0..2)
    assert_bytesplice_result("yehello", S("hello"), 0...0, "bye", 1..2)

    assert_bytesplice_raise(TypeError, S("hello"), 0, "bye")

    assert_bytesplice_raise(IndexError, S("こんにちは"), -16, 0, "bye")
    assert_bytesplice_result("byeこんにちは", S("こんにちは"), -15, 0, "bye")
    assert_bytesplice_result("byeこんにちは", S("こんにちは"), 0, 0, "bye")
    assert_bytesplice_raise(IndexError, S("こんにちは"), 1, 0, "bye")
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 1, "bye")
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 2, "bye")
    assert_bytesplice_result("byeんにちは", S("こんにちは"), 0, 3, "bye")
    assert_bytesplice_result("こんにちはbye", S("こんにちは"), 15, 0, "bye")

    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 0, "さようなら", -16, 0)
    assert_bytesplice_result("こんにちはさようなら", S("こんにちは"), 15, 0, "さようなら", 0, 15)
    assert_bytesplice_result("さようなら", S("こんにちは"), 0, 15, "さようなら", 0, 15)
    assert_bytesplice_result("さんにちは", S("こんにちは"), 0, 3, "さようなら", 0, 3)
    assert_bytesplice_result("さようちは", S("こんにちは"), 0, 9, "さようなら", 0, 9)
    assert_bytesplice_result("ようなちは", S("こんにちは"), 0, 9, "さようなら", 3, 9)
    assert_bytesplice_result("ようちは", S("こんにちは"), 0, 9, "さようなら", 3, 6)
    assert_bytesplice_result("ようならちは", S("こんにちは"), 0, 9, "さようなら", 3, 12)
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 15, "さようなら", -16, 0)
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 15, "さようなら", 1, 0)
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 15, "さようなら", 2, 0)
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 15, "さようなら", 0, 1)
    assert_bytesplice_raise(IndexError, S("こんにちは"), 0, 15, "さようなら", 0, 2)
    assert_bytesplice_result("にちはちは", s = S("こんにちは"), 0, 9, s, 6, 9)

    assert_bytesplice_result("", S(""), 0, 0, "")
    assert_bytesplice_result("xxx", S(""), 0, 0, "xxx")

    assert_bytesplice_raise(ArgumentError, S("hello"), 0, 5, "bye", 0)
    assert_bytesplice_raise(ArgumentError, S("hello"), 0, 5, "bye", 0..-1)
    assert_bytesplice_raise(ArgumentError, S("hello"), 0..-1, "bye", 0, 3)
  end

  def test_append_bytes_into_binary
    buf = S("".b)
    assert_equal Encoding::BINARY, buf.encoding

    buf.append_as_bytes(S("hello"))
    assert_equal "hello".b, buf
    assert_equal Encoding::BINARY, buf.encoding

    buf.append_as_bytes(S("こんにちは"))
    assert_equal S("helloこんにちは".b), buf
    assert_equal Encoding::BINARY, buf.encoding
  end

  def test_append_bytes_into_utf8
    buf = S("")
    assert_equal Encoding::UTF_8, buf.encoding

    buf.append_as_bytes(S("hello"))
    assert_equal S("hello"), buf
    assert_equal Encoding::UTF_8, buf.encoding
    assert_predicate buf, :ascii_only?
    assert_predicate buf, :valid_encoding?

    buf.append_as_bytes(S("こんにちは"))
    assert_equal S("helloこんにちは"), buf
    assert_equal Encoding::UTF_8, buf.encoding
    refute_predicate buf, :ascii_only?
    assert_predicate buf, :valid_encoding?

    buf.append_as_bytes(S("\xE2\x82".b))
    assert_equal S("helloこんにちは\xE2\x82"), buf
    assert_equal Encoding::UTF_8, buf.encoding
    refute_predicate buf, :valid_encoding?

    buf.append_as_bytes(S("\xAC".b))
    assert_equal S("helloこんにちは€"), buf
    assert_equal Encoding::UTF_8, buf.encoding
    assert_predicate buf, :valid_encoding?
  end

  def test_append_bytes_into_utf32
    buf = S("abc".encode(Encoding::UTF_32LE))
    assert_equal Encoding::UTF_32LE, buf.encoding

    buf.append_as_bytes("def")
    assert_equal Encoding::UTF_32LE, buf.encoding
    refute_predicate buf, :valid_encoding?
  end

  def test_chilled_string
    chilled_string = eval('"chilled"')

    assert_not_predicate chilled_string, :frozen?

    assert_not_predicate chilled_string.dup, :frozen?
    assert_not_predicate chilled_string.clone, :frozen?

    # @+ treat the original string as frozen
    assert_not_predicate(+chilled_string, :frozen?)
    assert_not_same chilled_string, +chilled_string

    # @- treat the original string as mutable
    assert_predicate(-chilled_string, :frozen?)
    assert_not_same chilled_string, -chilled_string
  end

  def test_chilled_string_setivar
    deprecated = Warning[:deprecated]
    Warning[:deprecated] = false

    String.class_eval <<~RUBY, __FILE__, __LINE__ + 1
      def setivar!
        @ivar = 42
        @ivar
      end
    RUBY
    chilled_string = eval('"chilled"')
    begin
      assert_equal 42, chilled_string.setivar!
    ensure
      String.undef_method(:setivar!)
    end
  ensure
    Warning[:deprecated] = deprecated
  end

  def test_chilled_string_substring
    deprecated = Warning[:deprecated]
    Warning[:deprecated] = false
    chilled_string = eval('"a chilled string."')
    substring = chilled_string[0..-1]
    assert_equal("a chilled string.", substring)
    chilled_string[0..-1] = "This string is defrosted."
    assert_equal("a chilled string.", substring)
  ensure
    Warning[:deprecated] = deprecated
  end

  def test_encode_fallback_raise_memory_leak
    {
      "hash" => <<~RUBY,
        fallback = Hash.new { raise MyError }
      RUBY
      "proc" => <<~RUBY,
        fallback = proc { raise MyError }
      RUBY
      "method" => <<~RUBY,
        def my_method(_str) = raise MyError
        fallback = method(:my_method)
      RUBY
      "aref" => <<~RUBY,
        fallback = Object.new
        def fallback.[](_str) = raise MyError
      RUBY
    }.each do |type, code|
      assert_no_memory_leak([], <<~PREPARE, <<~RUBY, "fallback type is #{type}", rss: true, samples: 2..100)
        class MyError < StandardError; end
        #{code}
      PREPARE
        1000.times do |i|
          "\\ufffd".encode(Encoding::US_ASCII, fallback:)
        rescue MyError
        end
      RUBY
    end
  end

  def test_encode_fallback_too_big_memory_leak
    {
      "hash" => <<~RUBY,
        fallback = Hash.new { "\\uffee" }
      RUBY
      "proc" => <<~RUBY,
        fallback = proc { "\\uffee" }
      RUBY
      "method" => <<~RUBY,
        def my_method(_str) = "\\uffee"
        fallback = method(:my_method)
      RUBY
      "aref" => <<~RUBY,
        fallback = Object.new
        def fallback.[](_str) = "\\uffee"
      RUBY
    }.each do |type, code|
      assert_no_memory_leak([], <<~PREPARE, <<~RUBY, "fallback type is #{type}", rss: true, samples: 2..100)
        class MyError < StandardError; end
        #{code}
      PREPARE
        1000.times do |i|
          "\\ufffd".encode(Encoding::US_ASCII, fallback:)
        rescue ArgumentError
        end
      RUBY
    end
  end

  def test_encode_fallback_not_string_memory_leak
    {
      "hash" => <<~RUBY,
        fallback = Hash.new { Object.new }
      RUBY
      "proc" => <<~RUBY,
        fallback = proc { Object.new }
      RUBY
      "method" => <<~RUBY,
        def my_method(_str) = Object.new
        fallback = method(:my_method)
      RUBY
      "aref" => <<~RUBY,
        fallback = Object.new
        def fallback.[](_str) = Object.new
      RUBY
    }.each do |type, code|
      assert_no_memory_leak([], <<~PREPARE, <<~RUBY, "fallback type is #{type}", rss: true, samples: 2..100)
        class MyError < StandardError; end
        #{code}
      PREPARE
        1000.times do |i|
          "\\ufffd".encode(Encoding::US_ASCII, fallback:)
        rescue TypeError
        end
      RUBY
    end
  end

  def test_bytesplice_self_with_different_length
    bug22710 = '[Bug #22710]'
    [
      ["lohello", "hello", 0, 0, 3, 2],
      ["hellohe", "hello", 5, 0, 0, 2],
      ["hhellello", "hello", 1, 0, 0, 4],
      ["hhellllo", "hello", 1, 1, 0, 4],
      ["hellohello", "hello", 0, 0, 0, 5],
      ["ho", "hello", 0, 4, 0, 1],
      ["oo", "hello", 0, 4, 4, 1],
      ["ちはこんにちは", "こんにちは", 0, 0, 9, 6],
    ].each do |expected, str, beg, len, vbeg, vlen|
      s = S(str)
      assert_equal(expected, s.bytesplice(beg, len, s, vbeg, vlen), bug22710)
      s = S(str)
      assert_equal(expected,
                   s.bytesplice(beg...beg + len, s, vbeg...vbeg + vlen),
                   bug22710)
    end
  end

  def test_bytesplice_coderange_of_partial_source
    bug22711 = '[Bug #22711]'
    [
      [0, 1, "a\u00e9", 0, 1, "abc", true],
      [0, 0, "a\u00e9", 1, 2, "\u00e9abc", false],
      [3, 0, "\u00e9a", 2, 1, "abca", true],
      [0, 1, "a\xff", 0, 1, "abc", true],
    ].each do |beg, len, val, vbeg, vlen, expected, ascii_only|
      [
        [beg, len, val, vbeg, vlen],
        [beg...beg + len, val, vbeg...vbeg + vlen],
      ].each do |args|
        s = S("abc")
        s.ascii_only?
        val.valid_encoding?
        s.bytesplice(*args)
        assert_equal(expected, s, bug22711)
        assert_equal(ascii_only, s.ascii_only?, bug22711)
        assert_predicate(s, :valid_encoding?, bug22711)
        assert_equal(expected.hash, s.hash, bug22711)
      end
    end
  end

  def test_bytesplice_broken_source_forming_valid_character
    bug22711 = '[Bug #22711]'
    s = S("aa").force_encoding(Encoding::Shift_JIS)
    s.ascii_only?
    val = "\x82".force_encoding(Encoding::Shift_JIS)
    val.valid_encoding?
    s.bytesplice(0, 0, val, 0, 1)
    assert_predicate(s, :valid_encoding?, bug22711)
  end

  def test_aset_regexp_broken_source_forming_valid_character
    bug22711 = '[Bug #22711]'
    s = S("aa").force_encoding(Encoding::Shift_JIS)
    s.ascii_only?
    val = "\x82".force_encoding(Encoding::Shift_JIS)
    val.valid_encoding?
    s[/(?=a)/] = val
    assert_predicate(s, :valid_encoding?, bug22711)
  end

  def test_insert_empty_ascii_incompatible_string
    bug22713 = '[Bug #22713]'
    e = String.new("", encoding: Encoding::UTF_16LE)
    {
      "a" => [
        ->(s) { s[1, 1] = e },
        ->(s) { s[1..1] = e },
        ->(s) { s[/@/] = e },
        ->(s) { s["@"] = e },
        ->(s) { s.bytesplice(1, 1, e) },
        ->(s) { s.bytesplice(1, 1, e, 0, 0) },
      ],
      "a@" => [
        ->(s) { s[1, 0] = e },
        ->(s) { s[0, 0] = e },
        ->(s) { s.insert(1, e) },
        ->(s) { s.bytesplice(1, 0, e) },
      ],
    }.each do |expected, procs|
      procs.each do |pr|
        s = S("a@")
        s.ascii_only?
        pr.call(s)
        assert_equal(expected, s, bug22713)
        assert_predicate(s, :ascii_only?, bug22713)
        assert_equal(expected.hash, s.hash, bug22713)
      end
    end
  end

  def test_empty_ascii_incompatible_string_is_not_ascii_only
    bug22722 = '[Bug #22722]'
    [Encoding::UTF_16LE, Encoding::UTF_16BE].each do |enc|
      %i[length size chars codepoints grapheme_clusters].each do |m|
        s = String.new("", encoding: enc)
        s.__send__(m)
        assert_not_predicate(s, :ascii_only?, "#{bug22722} #{enc} #{m}")
      end

      {
        "read(0)" => ->(f, s) { f.read(0, s) },
        "read at EOF" => ->(f, s) { f.seek(0, :END); f.read(1, s) },
        "readpartial at EOF" => ->(f, s) {
          f.seek(0, :END)
          assert_raise(EOFError) { f.readpartial(1, s) }
        },
        "sysread at EOF" => ->(f, s) {
          f.sysseek(0, :END)
          assert_raise(EOFError) { f.sysread(1, s) }
        },
      }.each do |name, pr|
        s = "ab".encode(enc)
        File.open(__FILE__) {|f| pr.call(f, s)}
        assert_equal("", s.b)
        assert_equal(enc, s.encoding)
        assert_not_predicate(s, :ascii_only?, "#{bug22722} #{enc} #{name}")
      end
    end
  end

  # rb_memsearch(): the substring search behind index, include?, split, ...

  MEMSEARCH_OFFSETS = [0, 1, 15, 16, 31, 32, 63, 64].freeze

  # Every needle length up to 64 in every haystack length up to 256, with the
  # match at each vector block boundary and at the very end of the haystack.
  def test_memsearch_short_lengths
    shapes = {
      text: ->(m) { [("A".."Z").cycle.take(m).join, "#"] },
      run:  ->(m) { ["a" * (m - 1) + "b", "a"] },          # a^k b in a^n
      nul:  ->(m) { ["\0\xFF".b * (m / 2) + "\x01".b * (m % 2), "\0".b] },
    }
    (0..64).each do |m|
      shapes.each do |shape, gen|
        next if m < 2 and shape != :text
        needle, fill = gen[m]
        needle = needle.b
        bad = []
        (0..256).each do |n|
          hay = S(fill.b * n)
          absent = (m == 0 ? 0 : nil)
          bad << [n, :absent] unless hay.byteindex(needle) == absent
          next if m > n or m == 0
          (MEMSEARCH_OFFSETS + [n - m]).each do |pos|
            next if pos > n - m
            hay = S(fill.b * n)
            hay[pos, m] = needle
            bad << [n, pos] unless hay.byteindex(needle) == pos and hay.include?(needle)
          end
        end
        assert_empty(bad, "m=#{m} #{shape}: wrong result at [n, pos]")
      end
    end
  end

  def test_memsearch_m17n
    {
      "cjk" => ["日本語のテキスト検索", "あいうえお"],
      "cyrillic" => ["Привет, мир", "абвгд"],
      "emoji" => ["😀🎉🚀💩", "😃😄"],
      "latin" => ["résumé naïve", "abc "],
    }.each do |name, (needle_src, fill)|
      (1..needle_src.size).each do |len|
        needle = needle_src[0, len]
        [0, 1, 5, 6, 21, 22, 70, 300].each do |k|
          hay = S(fill * k + needle + fill * 3)
          at = fill.size * k
          msg = "#{name} len=#{len} k=#{k}"
          assert_equal(at, hay.index(needle), msg)
          assert_equal(fill.bytesize * k, hay.byteindex(needle), msg)
          assert_equal(true, hay.include?(needle), msg)
          assert_equal([fill * k, needle, fill * 3], hay.partition(needle), msg)
          assert_equal([fill * k, fill * 3], hay.split(needle, -1), msg)
          assert_equal(fill * (k + 3), hay.sub(needle, ""), msg)
          assert_equal(fill * (k + 3), hay.gsub(needle, ""), msg)
          assert_equal([needle], hay.scan(needle), msg)
          assert_equal(needle, hay[needle], msg)
          assert_equal([fill * k + needle, fill * 3], hay.each_line(needle).to_a, msg)
          assert_nil(S(fill * (k + 3)).index(needle), msg)
          assert_nil(hay.index(needle + "\u3000"), msg)
        end
      end
    end

    # A match inside a character is not a match: the search has to go on.
    a = "\xA4\xA2\xA4\xA4".dup.force_encoding("EUC-JP")
    needle = "\xA2\xA4".dup.force_encoding("EUC-JP")
    assert_nil(S(a * 40).index(needle))
    assert_equal(80, S(a * 40 + needle + a).index(needle))
    assert_equal([a * 40, a], S(a * 40 + needle + a).split(needle))

    # Encodings with wider code units keep their own search.
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |enc|
      hay = S(("\u6162\u6364" * 50 + "\u6461\u0041").encode(enc))
      assert_equal(100, hay.index("\u6461".encode(enc)), enc)
      assert_equal(101, hay.index("A".encode(enc)), enc)
      assert_nil(hay.index("\u6263".encode(enc)), enc)
    end

    # All byte values, embedded NULs included.
    bin = S((0..255).map(&:chr).join.b * 3)
    256.times do |b|
      [2, 3, 5, 9, 17, 33].each do |len|
        needle = bin.to_s.byteslice(b, len)
        assert_equal(b, bin.byteindex(needle), "byte #{b} len #{len}")
        assert_equal(b + 256, bin.byteindex(needle, b + 1), "byte #{b} len #{len}")
      end
    end
    assert_equal(7, S("\0\0\0\0\0\0\0\0\0\0\1".b).byteindex("\0\0\0\1".b))
    assert_nil(S("\0".b * 300).byteindex("\0\0\1\0".b))
  end

  # Compare with Regexp, whose literal search shares no code with rb_memsearch.
  def test_memsearch_random
    rng = Random.new(20261218)
    alphabets = ["ab", "abc", "ACGT", "aaaaaaab", " etaoinshr", "\0\1".b, "あい😀ж"]
    2000.times do
      chars = alphabets[rng.rand(alphabets.size)].chars
      hay = Array.new(rng.rand(600)) { chars[rng.rand(chars.size)] }.join
      if hay.size > 0 and rng.rand(3) > 0
        from = rng.rand(hay.size)
        needle = hay[from, 1 + rng.rand(40)]
        needle[rng.rand(needle.size)] = chars[rng.rand(chars.size)] if rng.rand(2) == 0
      else
        needle = Array.new(1 + rng.rand(12)) { chars[rng.rand(chars.size)] }.join
      end
      re = Regexp.new(Regexp.escape(needle))
      assert_equal(hay.index(re), S(hay).index(needle), -> { "#{needle.inspect} in #{hay.inspect}" })
      assert_equal(hay.split(re, -1), S(hay).split(needle, -1), -> { "#{needle.inspect} in #{hay.inspect}" })
    end
  end

  private def memsearch_fibonacci(n)
    a, b = "a", "ab"
    a, b = b, b + a while b.size < n
    b[0, n]
  end

  private def memsearch_thue_morse(n)
    s = +"a"
    s << s.tr("ab", "ba") while s.size < n
    s[0, n]
  end

  # Inputs on which a search by shifting alone is quadratic, with the answers
  # known by construction.
  def test_memsearch_adversarial
    assert_nil(S("a" * 200_000).index("a" * 50_000 + "b"))
    assert_equal(150_000, S("a" * 200_000 + "b").index("a" * 50_000 + "b"))
    assert_nil(S("a" * 200_000).index("a" * 25_000 + "b" + "a" * 25_000))
    assert_equal(100_000, S("a" * 125_000 + "b" + "a" * 75_000).index("a" * 25_000 + "b" + "a" * 25_000))
    assert_nil(S("ab" * 100_000).index("ab" * 20_000 + "aa"))
    assert_equal(160_000, S("ab" * 100_000 + "aa").index("ab" * 20_000 + "aa"))

    fib = memsearch_fibonacci(200_000)
    tm = memsearch_thue_morse(200_000)
    [fib, tm].each do |text|
      [3, 8, 21, 144, 2_584, 46_368].each do |m|
        tail = text[-m, m]
        # A foreign byte makes the suffix match unique.
        assert_equal(text.size - m, S(text + "c").index(tail + "c"), "m=#{m}")
        assert_nil(S(text).index(tail + "c"), "m=#{m}")
        assert_nil(S(text).index("c" + tail), "m=#{m}")
        assert_nil(S(text).index(tail[0, m / 2] + "c" + tail[m / 2, m]), "m=#{m}")
        assert_equal(tail, text[S(text).index(tail), m], "m=#{m}")
      end
    end

    # Anchor traps: the rare bytes of the needle are everywhere in the
    # haystack, only not in the right combination.
    trap = "z" + "e" * 30 + "q"
    decoy = "z" + "e" * 30 + "x" + "q" + "e" * 30
    assert_nil(S(decoy * 2_000).index(trap))
    assert_equal(decoy.size * 2_000, S(decoy * 2_000 + trap).index(trap))
    assert_nil(S("zq" * 100_000).index("zqzqzqzqqz"))
    assert_equal(200_000 - 8, S("zq" * 100_000 + "qz").index("zqzqzqzqqz"))

    # Deterministic transitions: Two-Way handoff, anchor promotion, and demotion.
    [
      ["a",               "abaaaa",   8,   40],
      ["bcbaccaab",       "bbbbcbca", 267, 328],
      ["aaaacabcaababac", "aacaacc",  820, 839],
    ].each do |unit, needle, pos, size|
      hay = S((unit * (size / unit.size + 1))[0, size])
      hay[pos, needle.size] = needle
      assert_equal(pos, hay.byteindex(needle), "unit=#{unit} pos=#{pos}")
    end

    # Nonzero memchr prefix across the lean/adaptive (256) and 64-byte group (320) boundaries.
    [255, 256, 257, 319, 320].each do |rel|
      hay = S("#" * 17 + "a" * (rel + 1) + "b")
      assert_equal(17 + rel, hay.byteindex("ab"), "rel=#{rel}")
    end
  end

  def test_memsearch_linear_time
    killers = {
      "a^k b" => ->(n) { ["a" * n, "a" * (n / 4) + "b"] },
      "a^k b a^k" => ->(n) { ["a" * n, "a" * (n / 8) + "b" + "a" * (n / 8)] },
      "(ab)^k aa" => ->(n) { ["ab" * (n / 2), "ab" * (n / 8) + "aa"] },
      "fibonacci" => ->(n) { f = memsearch_fibonacci(n); [f, f[-(n / 4), n / 4] + "c"] },
      "thue-morse" => ->(n) { t = memsearch_thue_morse(n); [t, t[-(n / 4), n / 4] + "c"] },
    }
    # Compare equal volumes of work. Measure the mix as a whole because
    # different sizes can select different anchors for an individual input.
    # A quadratic search costs about 128 times as much in the large batch.
    now = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
    small, large = [128, 1].map do |runs|
      pairs = killers.map do |name, gen|
        hay, needle = gen.call(524_288 / runs)
        assert_nil(hay.index(needle), name)
        [hay, needle]
      end
      Array.new(3) do
        start = now.call
        runs.times { pairs.each { |hay, needle| hay.index(needle) } }
        now.call - start
      end.min
    end
    assert_operator(large, :<=, 20 * small)
  end

  private

  def assert_bytesplice_result(expected, s, *args)
    assert_equal(expected, s.send(:bytesplice, *args))
    assert_equal(expected, s)
  end

  def assert_bytesplice_raise(e, s, *args)
    assert_raise(e) { s.send(:bytesplice, *args) }
  end

  def assert_index_like(method, expected, string, match, *rest)
    message = "#{method} with string does not affect $~"
    /.*/ =~ message
    md_before = $~
    assert_equal(expected, string.__send__(method, match, *rest))
    md_after = $~
    case match
    when Regexp
      if expected
        assert_not_nil(md_after)
        assert_not_same(md_before, md_after)
      else
        assert_nil(md_after)
      end
    else
      assert_same(md_before, md_after)
    end
    md_after
  end

  def assert_index(expected, string, match, *rest)
    assert_index_like(:index, expected, string, match, *rest)
  end

  def assert_rindex(expected, string, match, *rest)
    assert_index_like(:rindex, expected, string, match, *rest)
  end

  def assert_byteindex(expected, string, match, *rest)
    assert_index_like(:byteindex, expected, string, match, *rest)
  end

  def assert_byterindex(expected, string, match, *rest)
    assert_index_like(:byterindex, expected, string, match, *rest)
  end

  def assert_undump(str, *rest)
    assert_equal(str, str.dump.undump, *rest)
  end
end

class TestString2 < TestString
  def initialize(*args)
    super
    @cls = S2
  end

  def assert_capacity(capa, str, msg)
    assert_equal capa, Bug::String.capacity(str), msg
  end

  def test_capacity_inflation
    omit "this test is very GC specific" unless GC.config[:implementation] == 'default'

    orig = ("\u{30AF}" * 5)
    all_assertions_foreach(nil, Encoding::UTF_8, *WIDE_ENCODINGS) do |enc|
      assert_capacity(1024, S2.new(orig.encode(enc), encoding: "UTF-8", capacity: 1024), enc.name)
    end
  end

  def test_capacity_no_inflation
    omit "this test is very GC specific" unless GC.config[:implementation] == 'default'

    orig = "hello"
    all_assertions_foreach(nil, Encoding::UTF_8, *WIDE_ENCODINGS) do |enc|
      assert_capacity(1024, S2.new(orig, encoding: enc, capacity: 1024), enc.name)
    end
  end

  def test_capacity_no_overflow_on_append
    orig = ("\u{30AF}" * 5)
    all_assertions_foreach(nil, *WIDE_ENCODINGS) do |enc|
      encoded = orig.encode(enc)
      size = encoded.bytesize

      s = S2.new(encoded, encoding: "UTF-8", capacity: 200)
      s << "x" * 191
      assert_equal(size + 191, s.bytesize, enc.name)

      s = S2.new(encoded, encoding: "UTF-8", capacity: 207)
      s << "y" * 207
      assert_equal(size + 207, s.bytesize, enc.name)
    end
  end

  def test_singleton_new
    assert_raise TypeError do
      @cls.new.singleton_class.new
    end
  end

  def test_wide_encoding_terminator_without_capacity
    all_assertions_foreach(nil, *WIDE_ENCODINGS) do |enc|
      [*1..32, 1000].each do |n|
        orig = "a" * n
        s = S2.new(orig, encoding: enc)
        assert_operator(Bug::String.capacity(s), :>=, n, "#{enc.name} #{n}")
        assert_nil(Bug::String.cstr_term_char(s), "#{enc.name} #{n}")
        s[0, 0] = ""
        assert_equal(n, s.bytesize, "#{enc.name} #{n}")
        assert_equal("a" * n, orig, "#{enc.name} #{n}")

        s = S2.new("a" * n)
        s.__send__(:initialize, encoding: enc)
        assert_operator(Bug::String.capacity(s), :>=, n, "#{enc.name} #{n}")
        assert_nil(Bug::String.cstr_term_char(s), "#{enc.name} #{n}")
        s[0, 0] = ""
        assert_equal(n, s.bytesize, "#{enc.name} #{n}")
      end
    end
  end

  def test_wide_encoding_terminator_with_capacity
    all_assertions_foreach(nil, *WIDE_ENCODINGS) do |enc|
      orig = ("b" * 400).force_encoding(enc)

      s = S2.new(orig, capacity: 1)
      assert_equal(enc, s.encoding)
      assert_nil(Bug::String.cstr_term_char(s))

      s = S2.new(orig)
      s.__send__(:initialize, capacity: 100)
      assert_equal(enc, s.encoding)
      assert_empty(s)
      assert_nil(Bug::String.cstr_term_char(s))

      s = S2.new(orig)
      s.__send__(:initialize, s, capacity: 100)
      assert_equal(enc, s.encoding)
      assert_equal(orig, s)
      assert_nil(Bug::String.cstr_term_char(s))
    end
  end
end
