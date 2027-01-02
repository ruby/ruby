# frozen_string_literal: false
require 'test/unit'
require '-test-/string'

begin
  require 'rbconfig/sizeof'
rescue LoadError
  # OK, just skip
else
  $SIZEOF_VALUE = RbConfig::SIZEOF["void*"]
end


class Test_StringMemsearch < Test::Unit::TestCase
  def setup
    @ss = Bug::String.new("foobar")
    @wchar = Bug::String.new("foobar".encode(Encoding::UTF_16BE))
    @qchar = Bug::String.new("foobar".encode(Encoding::UTF_32BE))

    return unless defined? $SIZEOF_VALUE
    raise "SIZEOF_VALUE too big" if $SIZEOF_VALUE > 32 # UNLIKELY

    # 32 is chosen to be a multiple of SIZEOF_VALUE.
    # Other esoteric size of SIZEOF_VALUE should work,
    # but our test intention do not cover those cases.
    @qs = Bug::String.new((0...32).map { it.to_s(32) }.join)
  end

  def test_memsearch_longer
    assert_equal(-1, @ss.memsearch("foobarbaz"))
  end

  def test_memsearch_samesize
    assert_equal(0, @ss.memsearch("foobar"))
    assert_equal(-1, @ss.memsearch("foobaz"))
  end

  def test_memsearch_memchr
    assert_equal(5, @ss.memsearch("r"))
    assert_equal(-1, @ss.memsearch("z"))
  end

  def test_memsearch_ss
    assert_equal(0, @ss.memsearch("foo"))
    assert_equal(3, @ss.memsearch("bar"))
    assert_equal(-1, @ss.memsearch("baz"))
  end

  def test_memsearch_qs
    skip unless defined? @qs

    assert_equal(0, @qs.memsearch(@qs[0, $SIZEOF_VALUE+1]))
    assert_equal(3, @qs.memsearch(@qs[3, $SIZEOF_VALUE+1]))
    assert_equal(6, @qs.memsearch(@qs[6, $SIZEOF_VALUE+1]))
    assert_equal(-1, @qs.memsearch(@qs[6, $SIZEOF_VALUE+1]+ '$'))

    notfound = @qs[-2*$SIZEOF_VALUE, 2*$SIZEOF_VALUE -1 ] + '$'
    found = @qs[-2*$SIZEOF_VALUE, 2*$SIZEOF_VALUE]
    assert_equal(0, @qs.length%$SIZEOF_VALUE)
    assert_equal(-1, @qs.memsearch(notfound))
    assert_equal(@qs.length - 2*$SIZEOF_VALUE, @qs.memsearch(found))
  end

  def test_memsearch_qs_utf8_incomplete_char
    s = Bug::String.new("xabcdefgh\xE3zz")
    assert_equal(1, s.memsearch("abcdefgh\xE3"))
  end

  def test_memsearch_qs_utf8_invalid_sequence
    s = Bug::String.new("xxabcdefg\xE3hij")
    assert_equal(2, s.memsearch("abcdefg\xE3h"))
  end

  def test_memsearch_wchar
    assert_equal(0, @wchar.memsearch("foo".encode(Encoding::UTF_16BE)))
    assert_equal(6, @wchar.memsearch("bar".encode(Encoding::UTF_16BE)))
    assert_equal(-1, @wchar.memsearch("baz".encode(Encoding::UTF_16BE)))
  end

  def test_memsearch_qchar
    assert_equal(0, @qchar.memsearch("foo".encode(Encoding::UTF_32BE)))
    assert_equal(12, @qchar.memsearch("bar".encode(Encoding::UTF_32BE)))
    assert_equal(-1, @qchar.memsearch("baz".encode(Encoding::UTF_32BE)))
  end
end
