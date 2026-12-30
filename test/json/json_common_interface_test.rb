# frozen_string_literal: true

require_relative 'test_helper'

class JSONCommonInterfaceTest < Test::Unit::TestCase
  include JSON

  module MethodMissing
    def method_missing(name, *args); end
    def respond_to_missing?(name, include_private)
      true
    end
  end

  def setup
    @hash = {
      'a' => 2,
      'b' => 3.141,
      'c' => 'c',
      'd' => [ 1, "b", 3.14 ],
      'e' => { 'foo' => 'bar' },
      'g' => "\"\0\037",
      'h' => 1000.0,
      'i' => 0.001
    }

    @hash_with_method_missing = {
      'a' => 2,
      'b' => 3.141,
      'c' => 'c',
      'd' => [ 1, "b", 3.14 ],
      'e' => { 'foo' => 'bar' },
      'g' => "\"\0\037",
      'h' => 1000.0,
      'i' => 0.001
    }
    @hash_with_method_missing.extend MethodMissing

    @json = '{"a":2,"b":3.141,"c":"c","d":[1,"b",3.14],"e":{"foo":"bar"},'\
      '"g":"\\"\\u0000\\u001f","h":1000.0,"i":0.001}'
  end

  def test_parser
    assert_match(/::Parser\z/, JSON.parser.name)
  end

  def test_generator
    assert_match(/::(TruffleRuby)?Generator\z/, JSON.generator.name)
  end

  def test_state
    assert_match(/::(TruffleRuby)?Generator::State\z/, JSON.state.name)
  end

  def test_parse
    assert_equal [ 1, 2, 3, ], JSON.parse('[ 1, 2, 3 ]')
  end

  def test_parse_unknown_option
    error = assert_raise(ArgumentError) do
      JSON.parse('[]', quirks_mode: true)
    end
    assert_match "quirks_mode", error.message

    error = assert_raise(ArgumentError) do
      JSON.parse('[]', a: 1, b: 2)
    end
    assert_match "a, b", error.message
  end

  def test_parse_bang
    assert_equal [ 1, Infinity, 3, ], JSON.parse!('[ 1, Infinity, 3 ]')
  end

  def test_generate
    assert_equal '[1,2,3]', JSON.generate([ 1, 2, 3 ])
  end

  def test_generate_unknown_option
    error = assert_raise(ArgumentError) do
      JSON.generate([], quirks_mode: true)
    end
    assert_match "quirks_mode", error.message

    error = assert_raise(ArgumentError) do
      JSON.generate([], a: 1, b: 2)
    end
    assert_match(/unknown keywords: :?a, :?b/, error.message)
  end

  def test_fast_generate
    assert_equal '[1,2,3]', JSON.generate([ 1, 2, 3 ])
  end

  def test_pretty_generate
    assert_equal "[\n  1,\n  2,\n  3\n]", JSON.pretty_generate([ 1, 2, 3 ])
    assert_equal <<~JSON.strip, JSON.pretty_generate({ a: { b: "f"}, c: "d"})
      {
        "a": {
          "b": "f"
        },
        "c": "d"
      }
    JSON

    # Cause the state to be spilled on the heap.
    o = Object.new
    def o.to_s
      "Object"
    end
    actual = JSON.pretty_generate({ a: { b: o}, c: "d", e: "f"})
    assert_equal <<~JSON.strip, actual
      {
        "a": {
          "b": "Object"
        },
        "c": "d",
        "e": "f"
      }
    JSON
  end

  def test_load
    assert_equal @hash, JSON.load(@json)
    assert_equal nil, JSON.load(nil)
    assert_equal nil, JSON.load('')

    tempfile = Tempfile.open('@json')
    tempfile.write @json
    tempfile.rewind
    assert_equal @hash, JSON.load(tempfile)
    tempfile.close!

    stringio = StringIO.new(@json)
    stringio.rewind
    assert_equal @hash, JSON.load(stringio)

    tempfile = Tempfile.open('@json.gzip', mode: File::BINARY)
    gzw = Zlib::GzipWriter.new(tempfile)
    gzw.write(@json)
    gzw.close
    tempfile.open
    gzr = Zlib::GzipReader.new(tempfile)
    assert_equal @hash, JSON.load(gzr)
  ensure
    tempfile.close!
  end

  def test_load_with_proc
    visited = []
    JSON.load('{"foo": [1, 2, 3], "bar": {"baz": "plop"}}', proc { |o| visited << JSON.dump(o); o })

    expected = [
      '"foo"',
      '1',
      '2',
      '3',
      '[1,2,3]',
      '"bar"',
      '"baz"',
      '"plop"',
      '{"baz":"plop"}',
      '{"foo":[1,2,3],"bar":{"baz":"plop"}}',
    ]
    assert_equal expected, visited
  end

  def test_load_with_options
    json  = '{ "foo": NaN }'
    assert JSON.load(json, nil, allow_nan: true)['foo'].nan?
    assert JSON.load(json, allow_nan: true)['foo'].nan?
  end

  def test_load_null
    assert_equal nil, JSON.load(nil, nil, allow_blank: true)
    assert_raise(TypeError) { JSON.load(nil, nil, allow_blank: false) }
    assert_raise(JSON::ParserError) { JSON.load('', nil, allow_blank: false) }
    assert_raise(TypeError) { JSON.load([], nil, allow_blank: true) }
    assert_raise(TypeError) { JSON.load({}, nil, allow_blank: true) }
  end

  def test_unsafe_load
    string_able_klass = Class.new do
      def initialize(str)
        @str = str
      end

      def to_str
        @str
      end
    end

    io_able_klass = Class.new do
      def initialize(str)
        @str = str
      end

      def to_io
        StringIO.new(@str)
      end
    end

    assert_equal @hash, JSON.unsafe_load(@json)
    tempfile = Tempfile.open('@json')
    tempfile.write @json
    tempfile.rewind
    assert_equal @hash, JSON.unsafe_load(tempfile)
    stringio = StringIO.new(@json)
    stringio.rewind
    assert_equal @hash, JSON.unsafe_load(stringio)
    string_able = string_able_klass.new(@json)
    assert_equal @hash, JSON.unsafe_load(string_able)
    io_able = io_able_klass.new(@json)
    assert_equal @hash, JSON.unsafe_load(io_able)
    assert_equal nil, JSON.unsafe_load(nil)
    assert_equal nil, JSON.unsafe_load('')
  ensure
    tempfile.close!
  end

  def test_unsafe_load_with_proc
    visited = []
    JSON.unsafe_load('{"foo": [1, 2, 3], "bar": {"baz": "plop"}}', proc { |o| visited << JSON.dump(o); o })

    expected = [
      '"foo"',
      '1',
      '2',
      '3',
      '[1,2,3]',
      '"bar"',
      '"baz"',
      '"plop"',
      '{"baz":"plop"}',
      '{"foo":[1,2,3],"bar":{"baz":"plop"}}',
    ]
    assert_equal expected, visited
  end

  def test_unsafe_load_default_options
    too_deep = '[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[["Too deep"]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]'
    assert JSON.unsafe_load(too_deep, nil).is_a?(Array)
    nan_json = '{ "foo": NaN }'
    assert JSON.unsafe_load(nan_json, nil)['foo'].nan?
    assert_equal nil, JSON.unsafe_load(nil, nil)
    t = Time.new(2025, 9, 3, 14, 50, 0)
    assert_equal t.to_s, JSON.unsafe_load(JSON(t)).to_s
  end

  def test_unsafe_load_with_options
    nan_json = '{ "foo": NaN }'
    assert_raise(JSON::ParserError) { JSON.unsafe_load(nan_json, nil, allow_nan: false)['foo'].nan? }
    # make sure it still uses the defaults when something is provided
    assert JSON.unsafe_load(nan_json, nil, allow_blank: true)['foo'].nan?
    assert JSON.unsafe_load(nan_json, allow_nan: true)['foo'].nan?
  end

  def test_unsafe_load_null
    assert_equal nil, JSON.unsafe_load(nil, nil, allow_blank: true)
    assert_raise(TypeError) { JSON.unsafe_load(nil, nil, allow_blank: false) }
    assert_raise(JSON::ParserError) { JSON.unsafe_load('', nil, allow_blank: false) }
  end

  def test_dump
    too_deep = '[' * 101 + ']' * 101
    obj = eval(too_deep)
    assert_raise(JSON::NestingError) { dump(obj) }
    assert_equal too_deep, dump(obj, max_nesting: 101)

    assert_equal too_deep, JSON.dump(obj, StringIO.new, max_nesting: 101, strict: false).string
    assert_equal too_deep, dump(obj, StringIO.new, max_nesting: 101, strict: false).string
    assert_raise(JSON::GeneratorError) { JSON.dump(Object.new, StringIO.new, max_nesting: 101, strict: true).string }
    assert_raise(JSON::GeneratorError) { dump(Object.new, StringIO.new, max_nesting: 101, strict: true).string }

    assert_raise(JSON::NestingError) { dump(obj, nil, strict: false) }
    assert_equal too_deep, dump(obj, nil, max_nesting: 101, strict: false)
    assert_raise(JSON::NestingError) { dump(obj, StringIO.new, strict: false) }
    assert_raise(JSON::NestingError) { dump(obj, strict: false) }
    assert_equal too_deep, dump(obj, max_nesting: 101, strict: false)
    assert_raise(JSON::NestingError) { dump(obj, StringIO.new, strict: false) }
    assert_raise(JSON::NestingError) { dump(obj, strict: false) }
  end

  def test_dump_in_io
    io = StringIO.new
    assert_same io, JSON.dump([1], io)
    assert_equal "[1]", io.string

    big_object = ["a" * 10, "b" * 40, { foo: 1.23 }] * 5000
    io.rewind
    assert_same io, JSON.dump(big_object, io)
    assert_equal JSON.dump(big_object), io.string
  end

  def test_dump_in_gzip_writer
    compressed = StringIO.new("".b)
    writer = Zlib::GzipWriter.new(compressed)
    assert_same writer, JSON.dump(@hash, writer)
    writer.finish
    assert_equal JSON.dump(@hash), Zlib.gunzip(compressed.string)
  end

  def test_dump_to_writer_without_flush
    writer = Struct.new(:to_io) do
      def write(string)
        to_io.write(string.upcase)
      end
    end.new(StringIO.new)
    assert_same writer, JSON.dump("hello", writer)
    assert_equal '"HELLO"', writer.to_io.string
  end

  def test_dump_in_convertible_io
    io = StringIO.new
    wrapper = Struct.new(:to_io).new(io)
    assert_same io, JSON.dump([1], wrapper)
    assert_equal "[1]", io.string
  end

  def test_JSON
    assert_equal @json, JSON(@hash)
    assert_equal @json, JSON(@hash_with_method_missing)
    assert_equal @hash, JSON(@json)
  end

  def test_index
    assert_equal @json, JSON[@hash]
    assert_equal @json, JSON[@hash_with_method_missing]
    assert_equal @hash, JSON[@json]
  end

  def test_load_file
    test_load_shared(:load_file)
  end

  def test_load_file!
    test_load_shared(:load_file!)
  end

  def test_load_file_with_option
    test_load_file_with_option_shared(:load_file)
  end

  def test_load_file_with_option!
    test_load_file_with_option_shared(:load_file!)
  end

  def test_load_file_with_bad_default_external_encoding
    data = { "key" => "€" }
    temp_file_containing(JSON.dump(data)) do |path|
      loaded_data = with_external_encoding(Encoding::US_ASCII) do
        JSON.load_file(path)
      end
      assert_equal data, loaded_data
    end
  end

  def test_load_file_ignores_default_internal_encoding
    data = { "currency" => "€" }
    temp_file_containing(JSON.dump(data)) do |path|
      verbose = $VERBOSE
      previous = Encoding.default_internal
      $VERBOSE = nil
      Encoding.default_internal = Encoding::ISO_8859_1

      assert_equal data, JSON.load_file(path)
      assert_equal data, JSON.load_file!(path)
      assert_equal data, JSON::Coder.new.load_file(path)
    ensure
      Encoding.default_internal = previous
      $VERBOSE = verbose
    end
  end

  private

  def with_external_encoding(encoding)
    verbose = $VERBOSE
    $VERBOSE = nil
    previous_encoding = Encoding.default_external
    Encoding.default_external = encoding
    yield
  ensure
    Encoding.default_external = previous_encoding
    $VERBOSE = verbose
  end

  def test_load_shared(method_name)
    temp_file_containing(@json) do |filespec|
      assert_equal JSON.public_send(method_name, filespec), @hash
    end
  end

  def test_load_file_with_option_shared(method_name)
    temp_file_containing(@json) do |filespec|
      parsed_object = JSON.public_send(method_name, filespec, symbolize_names: true)
      key_classes = parsed_object.keys.map(&:class)
      assert_include(key_classes, Symbol)
      assert_not_include(key_classes, String)
    end
  end

  def temp_file_containing(text, file_prefix = '')
    raise "This method must be called with a code block." unless block_given?

    Tempfile.create(file_prefix) do |file|
      file << text
      file.close
      yield file.path
    end
  end
end
