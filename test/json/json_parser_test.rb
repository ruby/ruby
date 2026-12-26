# frozen_string_literal: true

require_relative 'test_helper'

class JSONParserTest < Test::Unit::TestCase
  include JSON

  def test_construction
    parser = JSON::Parser.new('test')
    assert_equal 'test', parser.source
  end

  def test_argument_encoding_unmodified
    source = "{}".encode(Encoding::UTF_16)
    JSON::Parser.new(source)
    assert_equal Encoding::UTF_16, source.encoding
  end

  def test_argument_encoding_for_binary_unmodified
    source = "{}".b
    JSON::Parser.new(source)
    assert_equal Encoding::ASCII_8BIT, source.encoding
  end

  def test_error_message_encoding
    bug10705 = '[ruby-core:67386] [Bug #10705]'
    json = ".\"\xE2\x88\x9A\""
    assert_equal(Encoding::UTF_8, json.encoding)
    e = assert_raise(JSON::ParserError) {
      JSON::Ext::Parser.new(json).parse
    }
    assert_equal(Encoding::UTF_8, e.message.encoding, bug10705)
    assert_include(e.message, json, bug10705)
  end

  def test_parsing
    parser = JSON::Parser.new('"test"')
    assert_equal 'test', parser.parse
  end

  def test_on_load_method
    on_load = ->(value) { Integer === value ? value + 1 : value }.method(:call)
    assert_equal [2], JSON.parse('[1]', on_load: on_load)
  end

  def test_on_load_invalid_type
    ['x', Object.new, Time.now].each do |on_load|
      assert_raise(TypeError) { JSON.parse('[1]', on_load: on_load) }
    end
  end

  def test_on_load_invalid_to_proc
    on_load = Object.new
    def on_load.to_proc
      method(:to_proc)
    end
    assert_raise(TypeError) { JSON.parse('[1]', on_load: on_load) }
  end

  def test_on_load_falsy
    [nil, false].each do |on_load|
      config = JSON::Parser::Config.new(on_load: on_load)
      assert_equal [1], config.parse('[1]')
    end
  end

  def test_parser_reset
    parser = Parser.new('{"a":"b"}')
    assert_equal({ 'a' => 'b' }, parser.parse)
    assert_equal({ 'a' => 'b' }, parser.parse)
  end

  def test_parse_values
    assert_equal(nil,      parse('null'))
    assert_equal(false,    parse('false'))
    assert_equal(true,     parse('true'))
    assert_equal(-23,      parse('-23'))
    assert_equal(23,       parse('23'))
    assert_in_delta(0.23,  parse('0.23'), 1e-2)
    assert_equal(0.0,      parse('0e0'))
    assert_equal(-0.0,     parse('-0e0'))
    assert_equal("",       parse('""'))
    assert_equal("foobar", parse('"foobar"'))
  end

  def test_parse_simple_arrays
    assert_equal([],             parse('[]'))
    assert_equal([],             parse('  [  ] '))
    assert_equal([ nil ],        parse('[null]'))
    assert_equal([ false ],      parse('[false]'))
    assert_equal([ true ],       parse('[true]'))
    assert_equal([ -23 ],        parse('[-23]'))
    assert_equal([ 23 ],         parse('[23]'))
    assert_equal_float([ 0.23 ], parse('[0.23]'))
    assert_equal_float([ 0.0 ],  parse('[0e0]'))
    assert_equal([""],           parse('[""]'))
    assert_equal(["foobar"],     parse('["foobar"]'))
    assert_equal([{}],           parse('[{}]'))
  end

  def test_parse_simple_objects
    assert_equal({}, parse('{}'))
    assert_equal({}, parse(' {   }   '))
    assert_equal({ "a" => nil }, parse('{   "a"   :  null}'))
    assert_equal({ "a" => nil }, parse('{"a":null}'))
    assert_equal({ "a" => false }, parse('{   "a"  :  false  }  '))
    assert_equal({ "a" => false }, parse('{"a":false}'))
    assert_raise(JSON::ParserError) { parse('{false}') }
    assert_equal({ "a" => true }, parse('{"a":true}'))
    assert_equal({ "a" => true }, parse('  { "a" :  true  }   '))
    assert_equal({ "a" => -23 }, parse('  {  "a"  :  -23  }  '))
    assert_equal({ "a" => -23 }, parse('  { "a" : -23 } '))
    assert_equal({ "a" => 23 }, parse('{"a":23  } '))
    assert_equal({ "a" => 23 }, parse('  { "a"  : 23  } '))
    assert_equal({ "a" => 0.23 }, parse(' { "a"  :  0.23 }  '))
    assert_equal({ "a" => 0.23 }, parse('  {  "a"  :  0.23  }  '))
    assert_equal({ "" => 123 }, parse('{"":123}'))
  end

  def test_parse_numbers
    assert_raise(JSON::ParserError) { parse('+23.2') }
    assert_raise(JSON::ParserError) { parse('+23') }
    assert_raise(JSON::ParserError) { parse('.23') }
    assert_raise(JSON::ParserError) { parse('023') }
    assert_raise(JSON::ParserError) { parse('-023') }
    assert_raise(JSON::ParserError) { parse('023.12') }
    assert_raise(JSON::ParserError) { parse('-023.12') }
    assert_raise(JSON::ParserError) { parse('023e12') }
    assert_raise(JSON::ParserError) { parse('-023e12') }
    assert_raise(JSON::ParserError) { parse('-') }
    assert_raise(JSON::ParserError) { parse('-.1') }
    assert_raise(JSON::ParserError) { parse('-e0') }
    assert_equal(23, parse('23'))
    assert_equal(-23, parse('-23'))
    assert_equal_float(3.141, parse('3.141'))
    assert_equal_float(-3.141, parse('-3.141'))
    assert_equal_float(3.141, parse('3141e-3'))
    assert_equal_float(3.141, parse('3141.1e-3'))
    assert_equal_float(3.141, parse('3141E-3'))
    assert_equal_float(3.141, parse('3141.0E-3'))
    assert_equal_float(-3.141, parse('-3141.0e-3'))
    assert_equal_float(-3.141, parse('-3141e-3'))
    assert_raise(ParserError) { parse('NaN') }
    assert parse('NaN', allow_nan: true).nan?
    assert_raise(ParserError) { parse('Infinity') }
    assert_equal(1.0/0, parse('Infinity', allow_nan: true))
    assert_raise(ParserError) { parse('-Infinity') }
    assert_equal(-1.0/0, parse('-Infinity', allow_nan: true))
    capture_output { assert_equal(Float::INFINITY, parse("23456789012E666")) }

    assert_parse_float "1.5e-99999999999999999999"
    assert_parse_float "1.5e-9223372036854775808"
    assert_parse_float "0.0e-99999999999999999999"
    assert_parse_float "-1.5e-99999999999999999999"
    assert_parse_float "123.456e-18446744073709551615"
  end

  INTEGER_FAST_PATH_BOUNDARIES = [
    "999999999999999999",    # 18 digits
    "1000000000000000000",   # narrowest 19 digits
    "9999999999999999999",   # widest 19 digits, still inside uint64_t
    "-999999999999999999",
    "-9223372036854775807",  # INT64_MAX, the widest negatable accumulator
    "-9223372036854775808",  # INT64_MIN, one past what negating a uint64_t covers
    "-9223372036854775809",
    "-9999999999999999999",  # widest negative 19 digits
    "10000000000000000000",  # narrowest 20 digits
    "18446744073709551614",
    "18446744073709551615",  # UINT64_MAX exactly, the last value the range check admits
    "18446744073709551616",  # 2**64, first value it must reject
    "18446744073709551617",
    "19999999999999999999",
    "99999999999999999999",  # widest 20 digits
    "-18446744073709551615", # negatives never take the 20 digit path
    "-18446744073709551616",
    "-99999999999999999999",
    "100000000000000000000", # 21 digits, always a bignum
    "-100000000000000000000",
  ].freeze

  def test_parse_integer_boundaries
    INTEGER_FAST_PATH_BOUNDARIES.each do |literal|
      expected = Integer(literal, 10)

      assert_equal(expected, parse(literal))
    end
  end

  def test_parse_bignum
    bignum = Integer('1234567890' * 10)
    assert_equal(bignum, JSON.parse(bignum.to_s))
    assert_equal(bignum.to_f, JSON.parse(bignum.to_s + ".0"))

    bignum = Integer('1234567890' * 50)
    assert_equal(bignum, JSON.parse(bignum.to_s))
    bignum_float = EnvUtil.suppress_warning { bignum.to_f }
    assert_equal(bignum_float, EnvUtil.suppress_warning { JSON.parse(bignum.to_s + ".0") })
  end

  def test_parse_explicit_float
    value = JSON.parse('2.75', decimal_class: Float)
    assert_instance_of Float, value
    assert_equal 2.75, value
  end

  def test_parse_rational
    value = JSON.parse('0.10000000000000001', decimal_class: Rational)
    assert_instance_of Rational, value
    assert_equal Rational(10000000000000001, 100000000000000000), value
  end

  def test_custom_decimal_class_can_keep_each_number
    decimal = Struct.new(:text)
    values = JSON.parse('[12.30,4.5]', decimal_class: decimal)
    assert_equal ['12.30', '4.5'], values.map(&:text)
  end

  def test_parse_bigdecimals
    assert_equal(BigDecimal,                             JSON.parse('{"foo": 9.01234567890123456789}', decimal_class: BigDecimal)["foo"].class)
    assert_equal(BigDecimal("0.901234567890123456789E1"),JSON.parse('{"foo": 9.01234567890123456789}', decimal_class: BigDecimal)["foo"]      )
  end if defined?(::BigDecimal)

  def test_parse_string_mixed_unicode
    assert_equal(["éé"], JSON.parse("[\"\\u00e9é\"]"))
  end

  def test_parse_more_complex_arrays
    a = [ nil, false, true, "foßbar", [ "n€st€d", true ], { "nested" => true, "n€ßt€ð2" => {} }]
    a.permutation.each do |perm|
      json = pretty_generate(perm)
      assert_equal perm, parse(json)
    end
  end

  def test_parse_complex_objects
    a = [ nil, false, true, "foßbar", [ "n€st€d", true ], { "nested" => true, "n€ßt€ð2" => {} }]
    a.permutation.each do |perm|
      s = "a"
      orig_obj = perm.inject({}) { |h, x| h[s.dup] = x; s = s.succ; h }
      json = pretty_generate(orig_obj)
      assert_equal orig_obj, parse(json)
    end
  end

  def test_parse_control_chars_in_string
    0.upto(31) do |ord|
      assert_raise JSON::ParserError do
        parse(%("#{ord.chr}"))
      end
    end
  end

  def test_parse_allowed_control_chars_in_string
    0.upto(31) do |ord|
      assert_equal ord.chr, parse(%("#{ord.chr}"), allow_control_characters: true)
    end
  end

  def test_parse_control_char_and_backslash
    backslash_and_control_char = "\\\t"
    assert_raise JSON::ParserError do
      JSON.parse(%("#{'a' * 30}#{backslash_and_control_char}"), allow_control_characters: true, allow_invalid_escape: false)
    end

    JSON.parse(%("#{'a' * 30}#{backslash_and_control_char}"), allow_control_characters: true, allow_invalid_escape: true)

    assert_equal ["a\u0000b", 2], JSON.parse("[\"a\\\x00b\", 2]", allow_control_characters: true, allow_invalid_escape: true)
  end

  def test_parse_invalid_escape
    assert_raise JSON::ParserError do
      parse(%("fo\\o"))
    end

    assert_equal "foo", parse(%("fo\\o"), allow_invalid_escape: true)
  end

  def test_parse_invalid_escape_non_ascii
    assert_equal "caf\u00e9", parse(%("caf\\\u00e9"), allow_invalid_escape: true)
    assert_equal "\u3042", parse(%("\\\u3042"), allow_invalid_escape: true)
    assert_equal "\u{1F600}", parse(%("\\\u{1F600}"), allow_invalid_escape: true)
  end

  def test_parse_arrays
    assert_equal([1,2,3], parse('[1,2,3]'))
    assert_equal([1.2,2,3], parse('[1.2,2,3]'))
    assert_equal([[],[[],[]]], parse('[[],[[],[]]]'))
    assert_equal([], parse('[]'))
    assert_equal([], parse('  [  ]  '))
    assert_equal([1], parse('[1]'))
    assert_equal([1], parse('  [ 1  ]  '))
    ary = [[1], ["foo"], [3.14], [4711.0], [2.718], [nil],
      [[1, -2, 3]], [false], [true]]
    assert_equal(ary,
      parse('[[1],["foo"],[3.14],[47.11e+2],[2718.0E-3],[null],[[1,-2,3]],[false],[true]]'))
    assert_equal(ary, parse(%Q{   [   [1] , ["foo"]  ,  [3.14] \t ,  [47.11e+2]\s
      , [2718.0E-3 ],\r[ null] , [[1, -2, 3 ]], [false ],[ true]\n ]  }))
  end

  def test_parse_json_primitive_values
    assert_raise(JSON::ParserError) { parse('') }
    assert_raise(TypeError) { parse(nil) }
    EnvUtil.suppress_warning do # still no warning in JRuby verions
      assert_raise(JSON::ParserError) { parse('  /* foo */ ') }
    end
    assert_equal nil, parse('null')
    assert_equal false, parse('false')
    assert_equal true, parse('true')
    assert_equal 23, parse('23')
    assert_equal 1, parse('1')
    assert_equal_float 3.141, parse('3.141'), 1E-3
    assert_equal 2 ** 64, parse('18446744073709551616')
    assert_equal 'foo', parse('"foo"')
    assert parse('NaN', allow_nan: true).nan?
    assert parse('Infinity', allow_nan: true).infinite?
    assert parse('-Infinity', allow_nan: true).infinite?
  end

  def test_parse_arrays_with_allow_trailing_comma
    assert_equal([], parse('[]', allow_trailing_comma: true))
    assert_equal([], parse('[]', allow_trailing_comma: false))
    assert_raise(JSON::ParserError) { parse('[,]', allow_trailing_comma: true) }
    assert_raise(JSON::ParserError) { parse('[,]', allow_trailing_comma: false) }

    assert_equal([1], parse('[1]', allow_trailing_comma: true))
    assert_equal([1], parse('[1]', allow_trailing_comma: false))
    assert_equal([1], parse('[1,]', allow_trailing_comma: true))
    assert_raise(JSON::ParserError) { parse('[1,]', allow_trailing_comma: false) }

    assert_equal([1, 2, 3], parse('[1,2,3]', allow_trailing_comma: true))
    assert_equal([1, 2, 3], parse('[1,2,3]', allow_trailing_comma: false))
    assert_equal([1, 2, 3], parse('[1,2,3,]', allow_trailing_comma: true))
    assert_raise(JSON::ParserError) { parse('[1,2,3,]', allow_trailing_comma: false) }

    assert_equal([1, 2, 3], parse('[  1  ,  2  ,  3  ]', allow_trailing_comma: true))
    assert_equal([1, 2, 3], parse('[  1  ,  2  ,  3  ]', allow_trailing_comma: false))
    assert_equal([1, 2, 3], parse('[  1  ,  2  ,  3  ,  ]', allow_trailing_comma: true))
    assert_raise(JSON::ParserError) { parse('[  1  ,  2  ,  3  ,  ]', allow_trailing_comma: false) }

    assert_equal({'foo' => [1, 2, 3]}, parse('{ "foo": [1,2,3] }', allow_trailing_comma: true))
    assert_equal({'foo' => [1, 2, 3]}, parse('{ "foo": [1,2,3] }', allow_trailing_comma: false))
    assert_equal({'foo' => [1, 2, 3]}, parse('{ "foo": [1,2,3,] }', allow_trailing_comma: true))
    assert_raise(JSON::ParserError) { parse('{ "foo": [1,2,3,] }', allow_trailing_comma: false) }
  end

  def test_parse_object_with_allow_trailing_comma
    assert_equal({}, parse('{}', allow_trailing_comma: true))
    assert_equal({}, parse('{}', allow_trailing_comma: false))
    assert_raise(JSON::ParserError) { parse('{,}', allow_trailing_comma: true) }
    assert_raise(JSON::ParserError) { parse('{,}', allow_trailing_comma: false) }

    assert_equal({'foo'=>'bar'}, parse('{"foo":"bar"}', allow_trailing_comma: true))
    assert_equal({'foo'=>'bar'}, parse('{"foo":"bar"}', allow_trailing_comma: false))
    assert_equal({'foo'=>'bar'}, parse('{"foo":"bar",}', allow_trailing_comma: true))
    assert_raise(JSON::ParserError) { parse('{"foo":"bar",}', allow_trailing_comma: false) }

    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{"foo":"bar","baz":"qux","quux":"garply"}', allow_trailing_comma: true)
    )
    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{"foo":"bar","baz":"qux","quux":"garply"}', allow_trailing_comma: false)
    )
    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{"foo":"bar","baz":"qux","quux":"garply",}', allow_trailing_comma: true)
    )
    assert_raise(JSON::ParserError) {
      parse('{"foo":"bar","baz":"qux","quux":"garply",}', allow_trailing_comma: false)
    }

    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{  "foo":"bar"  ,  "baz":"qux"  ,  "quux":"garply"  }', allow_trailing_comma: true)
    )
    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{  "foo":"bar"  ,  "baz":"qux"  ,  "quux":"garply"  }', allow_trailing_comma: false)
    )
    assert_equal(
      {'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'},
      parse('{  "foo":"bar"  ,  "baz":"qux"  ,  "quux":"garply"  ,  }', allow_trailing_comma: true)
    )
    assert_raise(JSON::ParserError) {
      parse('{  "foo":"bar"  ,  "baz":"qux"  ,  "quux":"garply"  ,  }', allow_trailing_comma: false)
    }

    assert_equal(
      [{'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'}],
      parse('[{"foo":"bar","baz":"qux","quux":"garply"}]', allow_trailing_comma: true)
    )
    assert_equal(
      [{'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'}],
      parse('[{"foo":"bar","baz":"qux","quux":"garply"}]', allow_trailing_comma: false)
    )
    assert_equal(
      [{'foo'=>'bar', 'baz'=>'qux', 'quux'=>'garply'}],
      parse('[{"foo":"bar","baz":"qux","quux":"garply",}]', allow_trailing_comma: true)
    )
    assert_raise(JSON::ParserError) {
      parse('[{"foo":"bar","baz":"qux","quux":"garply",}]', allow_trailing_comma: false)
    }
  end

  def test_parse_some_strings
    assert_equal([""], parse('[""]'))
    assert_equal(["\\"], parse('["\\\\"]'))
    assert_equal(['"'], parse('["\""]'))
    assert_equal(['\\"\\'], parse('["\\\\\\"\\\\"]'))
    assert_equal(
      ["\"\b\n\r\t\0\037"],
      parse('["\"\b\n\r\t\u0000\u001f"]')
    )
  end

  if RUBY_ENGINE != "jruby" # https://github.com/ruby/json/issues/138
    def test_parse_broken_string
      s = parse(%{["\x80"]})[0]
      assert_equal("\x80", s)
      assert_equal Encoding::UTF_8, s.encoding
      assert_equal false, s.valid_encoding?

      s = parse(%{["\x80"]}.b)[0]
      assert_equal("\x80", s)
      assert_equal Encoding::UTF_8, s.encoding
      assert_equal false, s.valid_encoding?

      input = %{["\x80"]}.dup.force_encoding(Encoding::US_ASCII)
      assert_raise(Encoding::InvalidByteSequenceError) { parse(input) }
    end
  end

  def test_invalid_unicode_escape
    assert_raise(JSON::ParserError) { parse('"\u"') }
    assert_raise(JSON::ParserError) { parse('"\ua"') }
    assert_raise(JSON::ParserError) { parse('"\uaa"') }
    assert_raise(JSON::ParserError) { parse('"\uaaa"') }
    assert_equal "\uaaaa", parse('"\uaaaa"')

    assert_raise(JSON::ParserError) { parse('"\u______"') }
    assert_raise(JSON::ParserError) { parse('"\u1_____"') }
    assert_raise(JSON::ParserError) { parse('"\u11____"') }
    assert_raise(JSON::ParserError) { parse('"\u111___"') }
  end

  def test_unicode_followed_by_newline
    # Ref: https://github.com/ruby/json/issues/912
    assert_equal "🌌\n".bytes, JSON.parse('"\ud83c\udf0c\n"').bytes
    assert_equal "🌌\n", JSON.parse('"\ud83c\udf0c\n"')
    assert_predicate JSON.parse('"\ud83c\udf0c\n"'), :valid_encoding?
  end

  def test_invalid_surogates
    assert_raise(JSON::ParserError) { parse('"\\uD800"') }
    assert_raise(JSON::ParserError) { parse('"\\uD800_________________"') }
    assert_raise(JSON::ParserError) { parse('"\\uD800\\u0041"') }
    assert_raise(JSON::ParserError) { parse('"\\uD800\\u004') }
    # Lone trailing surrogate (issue #1069): parser previously returned an
    # invalid-UTF-8 String instead of raising. Symmetric to the leading cases
    # above.
    assert_raise(JSON::ParserError) { parse('"\\uDC00"') }
    assert_raise(JSON::ParserError) { parse('"\\uDC00_________________"') }
    assert_raise(JSON::ParserError) { parse('"\\uDC00\\uD800"') }
    # Valid pair still parses to the astral codepoint U+10000.
    assert_predicate JSON.parse('"\\uD800\\uDC00"'), :valid_encoding?
    assert_equal "\u{10000}", JSON.parse('"\\uD800\\uDC00"')
  end

  def test_parse_big_integers
    json1 = JSON(orig = (1 << 31) - 1)
    assert_equal orig, parse(json1)
    json2 = JSON(orig = 1 << 31)
    assert_equal orig, parse(json2)
    json3 = JSON(orig = (1 << 62) - 1)
    assert_equal orig, parse(json3)
    json4 = JSON(orig = 1 << 62)
    assert_equal orig, parse(json4)
    json5 = JSON(orig = 1 << 64)
    assert_equal orig, parse(json5)
  end

  def test_parse_escaped_key
    doc = {
      "test\r1" => 1,
      "entries" => [
        "test\t2" => 2,
        "test\n3" => 3,
      ]
    }

    assert_equal doc, parse(JSON.generate(doc))
  end

  def test_parse_duplicate_key
    expected = {"a" => 2}

    assert_equal expected, parse('{"a": 1, "a": 2}', allow_duplicate_key: true)
    assert_raise(ParserError) { parse('{"a": 1, "a": 2}', allow_duplicate_key: false) }
    assert_raise(ParserError) { parse('{"a": 1, "a": 2}', allow_duplicate_key: false, symbolize_names: true) }

    assert_raise(ParserError) do
      fake_key = Object.new
      JSON.load('{"a": 1, "a": 2}', -> (obj) { obj == "a" ? fake_key : obj }, allow_duplicate_key: false)
    end
  end

  def test_parse_duplicate_key_escape
    error = assert_raise(ParserError) do
      JSON.parse('{"%s%s%s%s":1,"%s%s%s%s":2}', allow_duplicate_key: false)
    end
    assert_match "%s%s%s%s", error.message
  end

  def test_some_wrong_inputs
    assert_raise(ParserError) { parse('[] bla') }
    assert_raise(ParserError) { parse('[] 1') }
    assert_raise(ParserError) { parse('[] []') }
    assert_raise(ParserError) { parse('[] {}') }
    assert_raise(ParserError) { parse('{} []') }
    assert_raise(ParserError) { parse('{} {}') }
    assert_raise(ParserError) { parse('[NULL]') }
    assert_raise(ParserError) { parse('[FALSE]') }
    assert_raise(ParserError) { parse('[TRUE]') }
    assert_raise(ParserError) { parse('[07]    ') }
    assert_raise(ParserError) { parse('[0a]') }
    assert_raise(ParserError) { parse('[1.]') }
    assert_raise(ParserError) { parse('     ') }
  end

  def test_symbolize_names
    assert_equal({ "foo" => "bar", "baz" => "quux" },
      parse('{"foo":"bar", "baz":"quux"}'))
    assert_equal({ foo: "bar", baz: "quux" },
      parse('{"foo":"bar", "baz":"quux"}', symbolize_names: true))
  end

  def test_symbolize_names_invalid_utf8_key
    assert_raise(ParserError) { parse(%({"a\xff": 1}), symbolize_names: true) }
    assert_raise(ParserError) { parse(%({"\\n\xff": 1}), symbolize_names: true) }
    assert_raise(ParserError) { parse(%([{"a\xff": 1}]), symbolize_names: true) }
    assert_raise(ParserError) { parse(%({"\\\xff": 1}), symbolize_names: true, allow_invalid_escape: true) }
    assert_raise(ParserError) { JSON::Coder.new(symbolize_names: true).load(%({"a\xff": 1})) }

    # The parser caches up to 63 keys found inside arrays; the invalid key comes after the cache is full.
    keys = (1..70).map { |i| %({"k#{i}": 1}) }.join(",")
    assert_raise(ParserError) { parse(%([#{keys}, {"a\xff": 1}]), symbolize_names: true) }

    if RUBY_ENGINE != "jruby" # https://github.com/ruby/json/issues/138
      assert_equal({ "a\xff" => 1 }, parse(%({"a\xff": 1})))
    end
  end

  def test_symbolize_names_invalid_utf8_key_position
    omit "JRuby errors don't contain positions" if RUBY_ENGINE == "jruby"

    {
      %({"a\xff": 1}) => [2, "$"],
      %({"ok": {"a\xff": 1}}) => [9, "$.ok"],
      %([1, {"\\n\xff": 1}]) => [6, "$[1]"],
    }.each do |json, (column, path)|
      error = assert_raise(ParserError) { parse(json, symbolize_names: true) }
      assert_equal [1, column, path], [error.line, error.column, error.json_path], json.inspect
      assert error.message.start_with?("invalid UTF-8 in object key: "), error.message.inspect
    end
  end

  def test_freeze
    assert_predicate parse('{}', freeze: true), :frozen?
    assert_predicate parse('[]', freeze: true), :frozen?
    assert_predicate parse('"foo"', freeze: true), :frozen?

    assert_same(-'foo', parse('"foo"', freeze: true))
    assert_same(-'foo', parse('{"foo": 1}', freeze: true).keys.first)
  end

  def test_parse_comments
    json = <<~JSON
      {
        "key1":"value1", // eol comment
        "key2":"value2"  /* multi line
                          *  comment */,
        "key3":"value3"  /* multi line
                          // nested eol comment
                          *  comment */
      }
    JSON
    assert_equal(
      { "key1" => "value1", "key2" => "value2", "key3" => "value3" },
      parse(json, allow_comments: true))
    json = <<~JSON
      {
        "key1":"value1"  /* multi line
                          // nested eol comment
                          /* illegal nested multi line comment */
                          *  comment */
      }
    JSON
    assert_raise(ParserError) { parse(json, allow_comments: true) }
    json = <<~JSON
      {
        "key1":"value1"  /* multi line
                          // nested eol comment
                          /* legal nested multi line comment start sequence */
      }
    JSON
    assert_equal({ "key1" => "value1" }, parse(json, allow_comments: true))
    json = <<~JSON
      {
        "key1":"value1"  /* multi line
                         // nested eol comment
                         closed multi comment */
                         and again, throw an Error */
      }
    JSON
    assert_raise(ParserError) { parse(json, allow_comments: true) }
    json = <<~JSON
      {
        "key1":"value1"  /*/*/
      }
    JSON
    assert_equal({ "key1" => "value1" }, parse(json, allow_comments: true))
    assert_equal({}, parse('{} /**/', allow_comments: true))
    assert_equal({}, parse('{} // eol comment ending at eof', allow_comments: true))
    assert_raise(ParserError) { parse('{} /* comment not closed', allow_comments: true) }
    assert_raise(ParserError) { parse('{} /*/', allow_comments: true) }
    assert_raise(ParserError) { parse('{} /x wrong comment', allow_comments: true) }
    assert_raise(ParserError) { parse('{} /', allow_comments: true) }
    assert_equal({}, parse('/**/ {}', allow_comments: true))
    assert_raise(ParserError) { parse('/**/ {}', allow_comments: false) }
  end

  def test_nesting
    too_deep = '[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[["Too deep"]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]'
    too_deep_ary = eval too_deep
    assert_raise(JSON::NestingError) { parse too_deep }
    assert_raise(JSON::NestingError) { parse too_deep, max_nesting: 100 }
    ok = parse too_deep, max_nesting: 101
    assert_equal too_deep_ary, ok
    ok = parse too_deep, max_nesting: nil
    assert_equal too_deep_ary, ok
    ok = parse too_deep, max_nesting: false
    assert_equal too_deep_ary, ok
    ok = parse too_deep, max_nesting: 0
    assert_equal too_deep_ary, ok
    ok = parse too_deep, max_nesting: 2**31 - 1
    assert_equal too_deep_ary, ok
    assert_raise(RangeError) { parse too_deep, max_nesting: 2**31 }
    assert_raise(ArgumentError) { parse too_deep, max_nesting: -1 }
  end

  def test_backslash
    assert_raise(JSON::ParserError) do
      JSON.parse('"\\')
    end

    data = [ '\\.(?i:gif|jpe?g|png)$' ]
    json = '["\\\\.(?i:gif|jpe?g|png)$"]'
    assert_equal data, parse(json)

    data = [ '\\"' ]
    json = '["\\\\\""]'
    assert_equal data, parse(json)

    json = '["/"]'
    data = [ '/' ]
    assert_equal data, parse(json)

    json = '["\""]'
    data = ['"']
    assert_equal data, parse(json)

    json = '["\\/"]'
    data = ["/"]
    assert_equal data, parse(json)

    json = '["\/"]'
    data = [ '/' ]
    assert_equal data, parse(json)

    data = ['"""""""""""""""""""""""""']
    json = '["\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\""]'
    assert_equal data, parse(json)

    data = '["This is a "test" of the emergency broadcast system."]'
    json = "\"[\\\"This is a \\\"test\\\" of the emergency broadcast system.\\\"]\""
    assert_equal data, parse(json)

    data = '\tThis is a test of the emergency broadcast system.'
    json = "\"\\\\tThis is a test of the emergency broadcast system.\""
    assert_equal data, parse(json)

    data = 'This\tis a test of the emergency broadcast system.'
    json = "\"This\\\\tis a test of the emergency broadcast system.\""
    assert_equal data, parse(json)

    data = 'This is\ta test of the emergency broadcast system.'
    json = "\"This is\\\\ta test of the emergency broadcast system.\""
    assert_equal data, parse(json)

    data = 'This is a test of the emergency broadcast\tsystem.'
    json = "\"This is a test of the emergency broadcast\\\\tsystem.\""
    assert_equal data, parse(json)

    data = 'This is a test of the emergency broadcast\tsystem.\n'
    json = "\"This is a test of the emergency broadcast\\\\tsystem.\\\\n\""
    assert_equal data, parse(json)

    data = '"' * 15
    json = "\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\""
    assert_equal data, parse(json)

    data = "\"\"\"\"\"\"\"\"\"\"\"\"\"\"a"
    json = "\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"\\\"a\""
    assert_equal data, parse(json)

    data = "\u0001\u0001\u0001\u0001"
    json = "\"\\u0001\\u0001\\u0001\\u0001\""
    assert_equal data, parse(json)

    data = "\u0001a\u0001a\u0001a\u0001a"
    json = "\"\\u0001a\\u0001a\\u0001a\\u0001a\""
    assert_equal data, parse(json)

    data = "\u0001aa\u0001aa"
    json = "\"\\u0001aa\\u0001aa\""
    assert_equal data, parse(json)

    data = "\u0001aa\u0001aa\u0001aa"
    json = "\"\\u0001aa\\u0001aa\\u0001aa\""
    assert_equal data, parse(json)

    data = "\u0001aa\u0001aa\u0001aa\u0001aa\u0001aa\u0001aa"
    json = "\"\\u0001aa\\u0001aa\\u0001aa\\u0001aa\\u0001aa\\u0001aa\""
    assert_equal data, parse(json)

    data = "\u0001a\u0002\u0001a\u0002\u0001a\u0002\u0001a\u0002\u0001a\u0002\u0001a\u0002\u0001a\u0002\u0001a\u0002"
    json = "\"\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\\u0001a\\u0002\""
    assert_equal data, parse(json)

    data = "ab\u0002c"
    json = "\"ab\\u0002c\""
    assert_equal data, parse(json)

    data = "ab\u0002cab\u0002cab\u0002cab\u0002c"
    json = "\"ab\\u0002cab\\u0002cab\\u0002cab\\u0002c\""
    assert_equal data, parse(json)

    data = "ab\u0002cab\u0002cab\u0002cab\u0002cab\u0002cab\u0002c"
    json = "\"ab\\u0002cab\\u0002cab\\u0002cab\\u0002cab\\u0002cab\\u0002c\""
    assert_equal data, parse(json)

    data = "\n\t\f\b\n\t\f\b\n\t\f\b\n\t\f"
    json = "\"\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\\f\""
    assert_equal data, parse(json)

    data = "\n\t\f\b\n\t\f\b\n\t\f\b\n\t\f\b"
    json = "\"\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\\f\\b\""
    assert_equal data, parse(json)

    data = "a\n\t\f\b\n\t\f\b\n\t\f\b\n\t"
    json = "\"a\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\\f\\b\\n\\t\""
    assert_equal data, parse(json)
  end

  class SubArray < Array
    def <<(v)
      @shifted = true
      super
    end

    def shifted?
      @shifted
    end
  end

  class SubArrayWrapper
    def initialize
      @data = []
    end

    attr_reader :data

    def [](index)
      @data[index]
    end

    def <<(value)
      @data << value
      @shifted = true
    end

    def shifted?
      @shifted
    end
  end

  def test_parse_array_custom_array_derived_class
    res = parse('[1,2]', array_class: SubArray)
    assert_equal([1,2], res)
    assert_equal(SubArray, res.class)
    assert res.shifted?
  end

  def test_parse_array_custom_non_array_derived_class
    res = parse('[1,2]', array_class: SubArrayWrapper)
    assert_equal([1,2], res.data)
    assert_equal(1, res[0])
    assert_equal(SubArrayWrapper, res.class)
    assert res.shifted?
  end

  def test_parse_object
    assert_equal({}, parse('{}'))
    assert_equal({}, parse('  {  }  '))
    assert_equal({'foo'=>'bar'}, parse('{"foo":"bar"}'))
    assert_equal({'foo'=>'bar'}, parse('    { "foo"  :   "bar"   }   '))
  end

  class SubHash < Hash
    def []=(k, v)
      @item_set = true
      super
    end

    def item_set?
      @item_set
    end
  end

  class SubHash2 < Hash
    def to_json(*a)
      {
        JSON.create_id => self.class.name,
      }.merge(self).to_json(*a)
    end

    def self.json_create(o)
      o.delete JSON.create_id
      self[o]
    end
  end

  def test_parse_object_custom_hash_derived_class
    res = parse('{"foo":"bar"}', object_class: SubHash)
    assert_equal({"foo" => "bar"}, res)
    assert_equal(SubHash, res.class)
    assert res.item_set?
  end

  def test_freeze_custom_containers
    result = parse('{"items":[{}]}', object_class: SubHash, array_class: SubArray, freeze: true)

    assert_instance_of SubHash, result
    assert_instance_of SubArray, result["items"]
    assert_instance_of SubHash, result["items"].first
    assert_predicate result, :frozen?
    assert_predicate result["items"], :frozen?
    assert_predicate result["items"].first, :frozen?
  end

  def test_freeze_custom_container_before_on_load
    frozen_objects = []
    object_class = Class.new(Hash) do
      define_method(:freeze) do
        frozen_objects << self
        super()
        nil
      end
    end
    replacement = []
    on_load = ->(value) do
      assert_instance_of object_class, value
      assert_same frozen_objects.first, value
      assert_predicate value, :frozen?
      replacement
    end

    assert_same replacement, parse('{}', object_class: object_class, freeze: true, on_load: on_load)
    assert_not_predicate replacement, :frozen?
  end

  class OpenStructLike
    def initialize
      @attrs = {}
    end

    def [](k)
      @attrs[k.to_sym]
    end

    def []=(k, v)
      @attrs[k.to_sym] = v
    end

    def method_missing(name, *)
      @attrs.fetch(name) do
        super
      end
    end
  end

  def test_parse_object_custom_non_hash_derived_class
    res = parse('{"foo":"bar"}', object_class: OpenStructLike)
    assert_equal "bar", res.foo
    assert_equal "bar", res[:foo]
    assert_equal(OpenStructLike, res.class)
  end

  def test_generate_core_subclasses_with_default_to_json
    assert_equal '{"foo":"bar"}', JSON(SubHash["foo" => "bar"])
    assert_equal '["foo"]', JSON(SubArray["foo"])
  end

  def test_generate_of_core_subclasses
    obj = SubHash["foo" => SubHash["bar" => true]]
    obj_json = JSON(obj)
    obj_again = JSON(obj_json)
    assert_kind_of Hash, obj_again
    assert_kind_of Hash, obj_again['foo']
    assert obj_again['foo']['bar']
    assert_equal obj, obj_again
  end

  def test_parsing_frozen_ascii8bit_string
    assert_equal(
      { 'foo' => 'bar' },
      JSON('{ "foo": "bar" }'.b.freeze)
    )
  end

  def test_parse_error_message_length
    # Error messages aren't consistent across backends, but we can at least
    # enforce that if they include fragments of the source it should be of
    # reasonable size.
    error = assert_raise(JSON::ParserError) do
      JSON.parse('{"foo": ' + ('A' * 500) + '}')
    end
    assert_operator 80, :>, error.message.bytesize
  end

  def test_parse_error_incomplete_hash
    error = assert_raise(JSON::ParserError) do
      JSON.parse('{"input":{"firstName":"Bob","lastName":"Mob","email":"bob@example.com"}')
    end
    if RUBY_ENGINE == "ruby"
      assert_equal %(expected ',' or '}' after object value, got: EOF at line 1 column 72), error.message
    end
  end

  def test_parse_error_snippet
    error = assert_raise(JSON::ParserError) { JSON.parse("あああああああああああああああああああああああ") }
    assert_equal "unexpected character: 'ああああああああああ' at line 1 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("aあああああああああああああああああああああああ") }
    assert_equal "unexpected character: 'aああああああああああ' at line 1 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("abあああああああああああああああああああああああ") }
    assert_equal "unexpected character: 'abああああああああああ' at line 1 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("abcあああああああああああああああああああああああ") }
    assert_equal "unexpected character: 'abcあああああああああ' at line 1 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("[1,\n@") }
    assert_equal "unexpected character: '@' at line 2 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("[\n  1,\n  @\n]") }
    assert_equal "unexpected character: '@' at line 3 column 3", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse("@") }
    assert_equal "unexpected character: '@' at line 1 column 1", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse('"a" 日本') }
    assert_equal "unexpected token at end of stream '日本' at line 1 column 5", error.message

    error = assert_raise(JSON::ParserError) { JSON.parse('[1, é') }
    assert_equal "unexpected character: 'é' at line 1 column 5", error.message
  end

  def test_parse_error_snippet_multibyte_boundaries
    ['é', '日', '😀'].each do |char|
      ['', ' ', "\n", "\t", "\r"].each do |suffix|
        error = assert_raise(JSON::ParserError) { JSON.parse(char + suffix) }
        assert_equal "unexpected character: '#{char}' at line 1 column 1", error.message
      end

      (28..32).each do |padding|
        prefix = 'a' * padding
        fragment = prefix + char * ((32 - padding) / char.bytesize)
        error = assert_raise(JSON::ParserError) { JSON.parse(prefix + char * 20) }
        assert_equal "unexpected character: '#{fragment}' at line 1 column 1", error.message
        assert_predicate error.message, :valid_encoding?
      end
    end
  end

  def test_parse_error_snippet_invalid_utf8
    {
      "[\xff]" => "unexpected character: '\u{FFFD}]' at line 1 column 2",
      "[1, \xe3\x81]" => "unexpected character: '\u{FFFD}]' at line 1 column 5",
      # The 32-byte snippet loses at most 3 trailing continuation bytes.
      "[#{"\x80" * 40}]" => "unexpected character: '#{"\u{FFFD}" * 29}' at line 1 column 2",
      "\"a\" \xff" => "unexpected token at end of stream '\u{FFFD}' at line 1 column 5",
    }.each do |json, message|
      error = assert_raise(JSON::ParserError) { JSON.parse(json) }
      assert_predicate error.message, :valid_encoding?, json.inspect
      assert_equal message, error.message, json.inspect
    end

    omit "JSON::ResumableParser not available" unless defined?(JSON::ResumableParser)

    parser = JSON::ResumableParser.new
    parser << "[\xff]"
    error = assert_raise(JSON::ParserError) { parser.parse }
    assert_equal "unexpected character: '\u{FFFD}]'", error.message
  end

  def test_parse_error_snippet_control_characters
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\t' at line 1 column 3") { JSON.parse("\"a\tb\"") }
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\n' at line 1 column 3") { JSON.parse("\"a\nb\"") }
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\r' at line 1 column 3") { JSON.parse("\"a\rb\"") }
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\u0000' at line 1 column 3") { JSON.parse("\"a\0b\"") }
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\u0001b\"' at line 1 column 3") { JSON.parse("\"a\x01b\"") }
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\u001fb\"' at line 1 column 3") { JSON.parse("\"a\x1fb\"") }
    assert_raise_with_message(JSON::ParserError, "unexpected NULL byte: '\\u0000' at line 1 column 2") { JSON.parse("[\0]") }
    assert_raise_with_message(JSON::ParserError, "unexpected character: '\\u0001\\b\\f]' at line 1 column 4") { JSON.parse("[1,\x01\b\f]") }
    assert_raise_with_message(JSON::ParserError, "expected object key, got '\\u0000' at line 1 column 2") { JSON.parse("{\0}") }
    assert_raise_with_message(JSON::ParserError, "expected object key, got: '\\u0001}' at line 1 column 9") { JSON.parse("{\"a\":1,\t\x01}") }

    omit "JSON::ResumableParser not available" unless defined?(JSON::ResumableParser)

    parser = JSON::ResumableParser.new
    parser << "[\"a\tb\"]"
    assert_raise_with_message(JSON::ParserError, "invalid ASCII control character in string: '\\t'") { parser.parse }
  end

  def test_parse_error_json_path
    assert_parse_error_at "$", "xyz"
    assert_parse_error_at "$.a", '{"a": xyz}'
    assert_parse_error_at "$[3]", '[1, 2, "hi", xyz]'
    assert_parse_error_at "$.a[1].b", '{"a": [1, {"b": xyz}]}'
    assert_parse_error_at "$.a", '{"a": 1 xyz}'
    assert_parse_error_at "$", '{"a": 1, xyz}'

    assert_parse_error_at "$.a.b.c", '{"a": {"b": {"c"'
    assert_parse_error_at "$.a.b.c", '{"a": {"b": {"c":'
    assert_parse_error_at "$.a.b", '{"a": {"b": {"c": 1, "d'

    assert_parse_error_at "$[4]", '[1,2,3,4,5'
    assert_parse_error_at "$[5]", '[1,2,3,4,5,'
    assert_parse_error_at "$[5]", '[1,2,3,4,5,]'

    if RUBY_ENGINE != "jruby"
      assert_parse_error_at %($["\xff"][1]), %({"\xff":[1,x]})
    end
  end

  def test_parse_error_position
    error = assert_raise(JSON::ParserError) { JSON.parse("[1,\n@") }
    assert_equal 2, error.line
    assert_equal 1, error.column

    error = assert_raise(JSON::ParserError) { JSON.parse('{"a": {"b": [1, {"c": 1, "c": 2}]}}') }
    assert_equal 1, error.line
    assert_equal 17, error.column
  end

  def test_parse_error_position_at_newline
    ["[1,\n\"ab\ncd\"]", "[1,\n\"日本\ncd\"]"].each do |json|
      error = assert_raise(JSON::ParserError) { JSON.parse(json) }
      assert_equal 2, error.line
      assert_equal 4, error.column
      assert_include error.message, 'at line 2 column 4'
    end
  end

  def test_parse_error_position_with_multibyte_characters
    {
      '["日本", @]' => [1, 8],
      "[\n\"é日😀\", @" => [2, 8],
      '{"日本":{"a":1,"a":2}}' => [1, 7],
      '["日本",' => [1, 7],
      "[1,\n" => [2, 1],
      '' => [1, 1],
    }.each do |json, (line, column)|
      error = assert_raise(JSON::ParserError) { JSON.parse(json) }
      assert_equal line, error.line
      assert_equal column, error.column
      assert_include error.message, "at line #{line} column #{column}"
    end
  end

  def test_parse_error_json_path_on_load
    assert_parse_error_at "$" do
      JSON.load('{"a": {"b": {"c":', -> (obj) {
        if String === obj
          BasicObject.new
        else
          obj
        end
      })
    end

    assert_parse_error_at "$.a" do
      JSON.load('{"a": {"b": {"c":', -> (obj) {
        if obj == "b"
          BasicObject.new
        else
          obj
        end
      })
    end
  end

  def test_parse_error_json_path_key_escaping
    assert_parse_error_at '$["hello world"]', '{"hello world": xyz}'
    assert_parse_error_at '$["a\"b"]', '{"a\"b": xyz}'
    assert_parse_error_at '$[""]', '{"": xyz}'
    assert_parse_error_at '$["a\nb"]', '{"a\nb": xyz}'
    assert_parse_error_at '$["a\tb"]', '{"a\tb": xyz}'
    assert_parse_error_at '$["a\rb"]', '{"a\rb": xyz}'
    assert_parse_error_at '$["a\bb"]', '{"a\bb": xyz}'
    assert_parse_error_at '$["a\fb"]', '{"a\fb": xyz}'
    assert_parse_error_at '$["a\u0001b"]', '{"a\u0001b": xyz}'
    assert_parse_error_at '$["あ"]', '{"あ": xyz}'
    assert_parse_error_at '$.foo["1x"]', '{"foo": {"1x": xyz}}'
  end

  def test_parse_error_json_path_symbolize_names
    assert_parse_error_at "$.a[1].b" do
      JSON.parse('{"a": [1, {"b": xyz}]}', symbolize_names: true)
    end
    assert_parse_error_at '$["hello world"]' do
      JSON.parse('{"hello world": xyz}', symbolize_names: true)
    end
    assert_parse_error_at "$.x.a" do
      JSON.parse('{"x": {"a": 1, "a": 2}}', symbolize_names: true)
    end
  end

  def test_parse_error_json_path_duplicate_key
    assert_parse_error_at "$.a", '{"a": 1, "a": 2}'
    assert_parse_error_at "$.x.a", '{"x": {"a": 1, "b": 2, "a": 3}}'
    assert_parse_error_at "$.arr[0].a", '{"arr": [{"a": 1, "a": 2}]}'
    assert_parse_error_at "$.x.a", '{"x": {"a": 1, "a": 2}}'
  end

  def test_parse_error_json_path_resumable
    omit "JSON::ResumableParser not available" unless defined?(JSON::ResumableParser)

    parser = JSON::ResumableParser.new
    parser << '{"a": [1, {"b": '
    parser.parse
    assert_parse_error_at "$.a[1].b" do
      parser << 'xyz'
      parser.parse
    end
  end

  def test_parse_leading_slash
    # ref: https://github.com/ruby/ruby/pull/12598
    assert_raise(JSON::ParserError) do
      JSON.parse("/foo/bar")
    end
  end

  def test_parse_whitespace_after_newline
    assert_equal [], JSON.parse("[\n#{' ' * (8 + 8 + 4 + 3)}]")
  end

  def test_frozen
    parser_config = JSON::Parser::Config.new({}).freeze
    assert_raise FrozenError do
      parser_config.send(:initialize, {})
    end
  end

  def test_config_prevent_double_initialize
    parser_config = JSON::Parser::Config.new(symbolize_names: true)
    assert_raise(TypeError) { parser_config.send(:initialize, {}) }
    assert_raise(TypeError) { parser_config.send(:initialize_copy, JSON::Parser::Config.new({})) }
    assert_same parser_config, parser_config.send(:initialize_copy, parser_config)
    assert_equal({ a: 1 }, parser_config.parse('{"a":1}'))
  end

  def test_config_initialize_during_parse
    parser_config = JSON::Parser::Config.new(on_load: ->(v) { parser_config.send(:initialize, { symbolize_names: true }) if v == 1; v })
    assert_raise(TypeError) { parser_config.parse('[{"name": 1}, {"name": 2}]') }
  end

  def test_config_initialize_copy_during_parse
    other = JSON::Parser::Config.new(symbolize_names: true)
    parser_config = JSON::Parser::Config.new(on_load: ->(v) { parser_config.send(:initialize_copy, other) if v == 1; v })
    assert_raise(TypeError) { parser_config.parse('[{"name": 1}, {"name": 2}]') }
  end

  def test_config_parse_before_initialize
    parser_config = JSON::Parser::Config.allocate
    assert_raise(TypeError) { parser_config.parse('{"a":1}') }
  end

  def test_config_parse_after_failed_initialize
    parser_config = JSON::Parser::Config.allocate
    assert_raise(ArgumentError) { parser_config.send(:initialize, { symbolize_names: true, unknown: 1 }) }
    assert_raise(TypeError) { parser_config.parse('{"a":1}') }
  end

  def test_config_dup
    on_load = ->(v) { Float === v ? v.to_s : v }
    parser_config = JSON::Parser::Config.new(symbolize_names: true, freeze: true, max_nesting: 2, on_load: on_load)
    copy = parser_config.dup
    result = copy.parse('{"a":1.5}')
    assert_equal({ a: "1.5" }, result)
    assert_predicate result, :frozen?
    assert_raise(JSON::NestingError) { copy.parse("[[[1]]]") }
    assert_equal({ a: "1.5" }, parser_config.clone.parse('{"a":1.5}'))
  end

  def test_mutating_source_string_during_parsing
    expected = ([1] * 100) + [2.3] + ([1] * 100)
    source = JSON.generate(expected)
    expected.delete_at(100)

    fake_decimal_class = Class.new
    fake_decimal_class.define_method(:initialize) do |number|
      source.tr!('1', '0')
      number.to_f
    end

    actual = JSON.parse(source, decimal_class: fake_decimal_class)
    actual.delete_at(100)
    assert_equal expected, actual
  end

  def test_mutating_source_string_with_known_coderange_during_parsing
    expected = ([1] * 100) + [2.3] + ([1] * 100)
    source = JSON.generate(expected)
    source.ascii_only? # caches the coderange, which lets JRuby's String#tr! write in place
    expected.delete_at(100)

    fake_decimal_class = Class.new
    fake_decimal_class.define_method(:initialize) do |number|
      source.tr!('1', '0')
      number.to_f
    end

    actual = JSON.parse(source, decimal_class: fake_decimal_class)
    actual.delete_at(100)
    assert_equal expected, actual
  end

  def test_adversary_encode
    fake_string = Class.new(String) do
      def encode(*)
        42
      end
    end

    assert_raise TypeError, Encoding::InvalidByteSequenceError do
      JSON.parse(fake_string.new("\xff".b, encoding: Encoding::UTF_16))
    end

    if RUBY_ENGINE != "jruby"
      fake_string = Class.new(String) do
        attr_reader :encoded_str

        def initialize(...)
          super
          @encoded_str = JSON.dump(1000.times.to_a)
        end

        def encode(*)
          @encoded_str
        end
      end

      fake = fake_string.new("blah", encoding: Encoding::UTF_16)
      assert_equal 1000.times.to_a, JSON.parse(fake, on_load: ->(v) {
        if v == 20
          fake.encoded_str.clear
        end
        v
      })
    end
  end

  private

  def assert_parse_float(float_str)
    assert_equal Float(float_str), JSON.parse(float_str)
  end

  def assert_equal_float(expected, actual, delta = 1e-2)
    Array === expected and expected = expected.first
    Array === actual and actual = actual.first
    assert_in_delta(expected, actual, delta)
  end

  def assert_parse_error_at(path, json = nil)
    error = assert_raise(JSON::ParserError) do
      if block_given?
        yield
      else
        JSON.parse(json)
      end
    end
    assert_equal path, error.json_path
  end
end
