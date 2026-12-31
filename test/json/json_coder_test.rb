# frozen_string_literal: true

require_relative 'test_helper'

class JSONCoderTest < Test::Unit::TestCase
  def test_json_coder_with_proc
    coder = JSON::Coder.new do |object|
      "[Object object]"
    end
    assert_equal %(["[Object object]"]), coder.dump([Object.new])
  end

  def test_json_coder_with_custom_to_json_at_root
    value = Object.new
    def value.to_json(*)
      '42'
    end

    coder = JSON::Coder.new { |object| 'converted' }
    assert_equal '"converted"', coder.dump(value)
    assert_equal '["converted"]', coder.dump([value])
    assert_raise(JSON::GeneratorError) { JSON::Coder.new.dump(value) }
    assert_equal '42', JSON.generate(value)
  end

  def test_json_coder_with_as_json_option
    callback = ->(object, is_key) { 42 }
    [callback, callback.method(:call)].each do |as_json|
      coder = JSON::Coder.new(as_json: as_json)
      assert_equal '[42]', coder.dump([Object.new])
    end
  end

  def test_json_coder_block_overrides_as_json_option
    coder = JSON::Coder.new(as_json: ->(object) { 1 }) { 2 }
    assert_equal '[2]', coder.dump([Object.new])
  end

  def test_json_coder_as_json_invalid_type
    assert_raise(TypeError) { JSON::Coder.new(as_json: 'x') }
  end

  def test_json_coder_rejects_disabling_strict_mode
    [false, nil].each do |strict|
      error = assert_raise(ArgumentError) { JSON::Coder.new(strict: strict) }
      assert_equal 'JSON::Coder requires strict mode', error.message
    end
    assert_raise(JSON::GeneratorError) { JSON::Coder.new.dump(Object.new) }
    assert_raise(JSON::GeneratorError) { JSON::Coder.new(strict: true).dump(Object.new) }
  end

  def test_json_coder_with_proc_with_unsupported_value
    coder = JSON::Coder.new do |object, is_key|
      assert_equal false, is_key
      Object.new
    end
    assert_raise(JSON::GeneratorError) { coder.dump([Object.new]) }
  end

  def test_json_coder_with_proc_returning_symbol
    coder = JSON::Coder.new { _1 }
    assert_equal %({"sym":"sym"}), coder.dump({ sym: :sym })
  end

  def test_json_coder_hash_key
    obj = Object.new
    coder = JSON::Coder.new do |obj, is_key|
      assert_equal true, is_key
      obj.to_s
    end
    assert_equal %({#{obj.to_s.inspect}:1}), coder.dump({ obj => 1 })

    coder = JSON::Coder.new { 42 }
    error = assert_raise JSON::GeneratorError do
      coder.dump({ obj => 1 })
    end
    assert_equal "Integer not allowed as object key in JSON", error.message
  end

  def test_json_coder_converted_key_collision
    coder = JSON::Coder.new { |object, _is_key| "n#{object}" }

    [{ 1 => 1, "n1" => 2 }, { "n1" => 1, 1 => 2 }, { 1 => 1, n1: 2 }].each do |hash|
      error = assert_raise(JSON::GeneratorError) { coder.dump(hash) }
      assert_equal %(detected duplicate key "n1" in #{hash.inspect}), error.message
    end

    assert_equal %({"n1":1,"1":2}), coder.dump({ 1 => 1, "1" => 2 })

    coder = JSON::Coder.new(allow_duplicate_key: true) { "a" }
    assert_equal %({"a":1,"a":2}), coder.dump({ 1 => 1, 2 => 2 })
  end

  def test_json_coder_converts_each_key_once
    calls = 0
    coder = JSON::Coder.new { |_object, _is_key| "k#{calls += 1}" }
    assert_equal %({"a":1,"k1":2,"k2":3}), coder.dump({ "a" => 1, 1 => 2, 2 => 3 })
    assert_equal 2, calls

    calls = 0
    coder = JSON::Coder.new { |_object, _is_key| (calls += 1) == 1 ? "a" : "b" }
    assert_raise(JSON::GeneratorError) { coder.dump({ 1 => 1, "a" => 2 }) }
  end

  def test_json_coder_renamed_invalid_key_collision
    coder = JSON::Coder.new { |_object, _is_key| "x" }
    hash = { "\xFF" => 1, "x" => 2 }
    error = assert_raise(JSON::GeneratorError) { coder.dump(hash) }
    assert_equal %(detected duplicate key "x" in #{hash.inspect}), error.message
  end

  def test_json_coder_ascii_only_binary_key
    coder = JSON::Coder.new { |obj| obj.to_s.upcase }
    assert_equal '{"abc":"def"}', coder.dump({ "abc".b => "def".b })
  end

  def test_json_coder_returning_same_non_utf8_key
    coder = JSON::Coder.new { |obj| obj }
    assert_equal '{"é":1}', coder.dump({ "\u00e9".encode(Encoding::ISO_8859_1) => 1 })
  end

  def test_json_coder_rfc8785_converted_keys
    time = Time.utc(1999)
    calls = []
    coder = JSON::Coder.new(rfc8785: true) do |object, is_key|
      calls << [object, is_key]
      object.year.to_s
    end
    input = { time => 1, '1999!' => 2, Time.utc(2000) => 3 }
    assert_equal '{"1999":1,"1999!":2,"2000":3}', coder.dump(input)
    assert_equal [[time, true], [Time.utc(2000), true]], calls
    assert_equal [time, '1999!', Time.utc(2000)], input.keys
  end

  def test_json_coder_rfc8785_converted_key_validation
    object = Object.new
    coder = JSON::Coder.new(rfc8785: true) { 42 }
    error = assert_raise(JSON::GeneratorError) { coder.dump(object => 1) }
    assert_equal 'Integer not allowed as object key in JSON', error.message
    assert_equal 42, error.invalid_object

    coder = JSON::Coder.new(rfc8785: true) { :a }
    assert_equal '{"a":1,"b":2}', coder.dump('b' => 2, object => 1)

    invalid = "\xFF"
    calls = 0
    coder = JSON::Coder.new(rfc8785: true) { calls += 1; invalid }
    error = assert_raise(JSON::GeneratorError) { coder.dump(object => 1) }
    assert_same invalid, error.invalid_object
    assert_equal 1, calls
  end

  def test_json_coder_rfc8785_converted_key_collision
    coder = JSON::Coder.new(rfc8785: true) { 'a' }
    assert_raise(JSON::GeneratorError) { coder.dump(Object.new => 1, 'a' => 2) }
    assert_raise(JSON::GeneratorError) { coder.dump(Object.new => 1, Object.new => 2) }
    assert_raise(JSON::GeneratorError) { coder.dump(Object.new => 1, :a => 2) }
  end

  def test_json_coder_rfc8785_invalid_encoding_key
    calls = []
    coder = JSON::Coder.new(rfc8785: true) do |object, is_key|
      calls << [object, is_key]
      'a'
    end
    assert_equal '{"a":1,"b":2}', coder.dump('b' => 2, "\xFF" => 1)
    assert_equal [["\xFF", true]], calls
  end

  def test_json_coder_rfc8785_strict_keys
    coder = JSON::Coder.new(rfc8785: true)

    object = Object.new
    error = assert_raise(JSON::GeneratorError) { coder.dump(object => 'a') }
    assert_equal 'Object not allowed as object key in JSON', error.message
    assert_same object, error.invalid_object

    error = assert_raise(JSON::GeneratorError) { coder.dump(1 => 'a') }
    assert_equal 'Integer not allowed as object key in JSON', error.message
    assert_equal 1, error.invalid_object

    assert_equal '{"a":1,"b":2}', coder.dump(b: 2, 'a' => 1)
    assert_equal "{\"é\":1}", coder.dump("\u00e9".encode(Encoding::ISO_8859_1) => 1)

    invalid_utf8 = "\xFF"
    error = assert_raise(JSON::GeneratorError) { coder.dump(invalid_utf8 => 1) }
    assert_equal 'source sequence is illegal/malformed utf-8', error.message
    assert_same invalid_utf8, error.invalid_object
  end

  def test_json_coder_options
    coder = JSON::Coder.new(array_nl: "\n") do |object|
      42
    end

    assert_equal "[\n42\n]", coder.dump([Object.new])
  end

  def test_json_coder_load
    coder = JSON::Coder.new
    assert_equal [1,2,3], coder.load("[1,2,3]")
  end

  def test_json_coder_load_options
    coder = JSON::Coder.new(symbolize_names: true)
    assert_equal({a: 1}, coder.load('{"a":1}'))
  end

  def test_json_coder_load_with_on_load_method
    on_load = ->(value) { Integer === value ? value + 1 : value }.method(:call)
    coder = JSON::Coder.new(on_load: on_load)
    assert_equal [2], coder.load('[1]')
  end

  def test_json_coder_on_load_invalid_type
    assert_raise(TypeError) { JSON::Coder.new(on_load: 'x') }
  end

  def test_json_coder_dump_NaN_or_Infinity
    coder = JSON::Coder.new { |o| o.inspect }
    assert_equal "NaN", coder.load(coder.dump(Float::NAN))
    assert_equal "Infinity", coder.load(coder.dump(Float::INFINITY))
    assert_equal "-Infinity", coder.load(coder.dump(-Float::INFINITY))
  end

  def test_json_coder_dump_NaN_or_Infinity_loop
    coder = JSON::Coder.new { |o| o.itself }
    error = assert_raise JSON::GeneratorError do
      coder.dump(Float::NAN)
    end
    assert_include error.message, "NaN not allowed in JSON"
  end

  def test_json_coder_string_invalid_encoding
    calls = 0
    coder = JSON::Coder.new do |object, is_key|
      calls += 1
      object
    end

    error = assert_raise JSON::GeneratorError do
      coder.dump("\xFF")
    end
    assert_equal "source sequence is illegal/malformed utf-8", error.message
    assert_equal 1, calls

    error = assert_raise JSON::GeneratorError do
      coder.dump({ "\xFF" => 1 })
    end
    assert_equal "source sequence is illegal/malformed utf-8", error.message
    assert_equal 2, calls

    calls = 0
    coder = JSON::Coder.new do |object, is_key|
      calls += 1
      object.dup
    end

    error = assert_raise JSON::GeneratorError do
      coder.dump("\xFF")
    end
    assert_equal "source sequence is illegal/malformed utf-8", error.message
    assert_equal 1, calls

    error = assert_raise JSON::GeneratorError do
      coder.dump({ "\xFF" => 1 })
    end
    assert_equal "source sequence is illegal/malformed utf-8", error.message
    assert_equal 2, calls

    calls = 0
    coder = JSON::Coder.new do |object, is_key|
      calls += 1
      object.bytes
    end

    assert_equal "[255]", coder.dump("\xFF")
    assert_equal 1, calls

    error = assert_raise JSON::GeneratorError do
      coder.dump({ "\xFF" => 1 })
    end
    assert_equal "Array not allowed as object key in JSON", error.message
    assert_equal 2, calls

    calls = 0
    coder = JSON::Coder.new do |object, is_key|
      calls += 1
      [object].pack("m")
    end

    assert_equal '"/w==\\n"', coder.dump("\xFF")
    assert_equal 1, calls

    assert_equal '{"/w==\\n":1}', coder.dump({ "\xFF" => 1 })
    assert_equal 2, calls
  end

  def test_json_coder_invalid_encoding_is_key
    calls = []
    coder = JSON::Coder.new do |object, is_key|
      calls << is_key
      is_key ? object.unpack1("H*") : object.bytes
    end

    assert_equal '{"ff":1}', coder.dump({ "\xFF" => 1 })
    assert_equal [true], calls

    calls.clear
    assert_equal "[254]", coder.dump("\xFE")
    assert_equal [false], calls

    calls.clear
    assert_equal '{"e9":1}', coder.dump({ "\xE9".dup.force_encoding(Encoding::ISO_8859_1) => 1 })
    assert_equal [true], calls
  end

  def test_json_coder_symbol_invalid_encoding
    symbol = "\xFF".b.to_sym

    calls = 0
    coder = JSON::Coder.new do |object, is_key|
      calls += 1
      object.bytes
    end

    assert_equal "[[255]]", coder.dump([symbol])
    assert_equal 1, calls

    coder = JSON::Coder.new { |object, is_key| nil }
    assert_equal "[null]", coder.dump([symbol])

    coder = JSON::Coder.new { |object, is_key| Object.new }
    assert_raise(JSON::GeneratorError) { coder.dump([symbol]) }

    coder = JSON::Coder.new { |object, is_key| symbol }
    error = assert_raise JSON::GeneratorError do
      coder.dump([symbol])
    end
    assert_equal "source sequence is illegal/malformed utf-8", error.message
  end

  def test_depth
    coder = JSON::Coder.new(object_nl: "\n", array_nl: "\n", space: " ", indent: "  ", depth: 1)
    assert_equal %({\n    "foo": 42\n  }), coder.dump(foo: 42)
  end

  def test_nesting_recovery
    coder = JSON::Coder.new
    ary = []
    ary << ary
    assert_raise JSON::NestingError do
      coder.dump(ary)
    end
    assert_equal '{"a":1}', coder.dump({ a: 1 })
  end

  def test_dump_concurrently
    coder = JSON::Coder.new
    expected = '{"a":{"b":[1,{"c":2}]}}'
    results = run_concurrently(20, 1000) { coder.dump({ a: { b: [1, { c: 2 }] } }) }
    assert_equal [expected], results.uniq
    assert_equal "[[]]", coder.dump([[]])
  end

  def test_dump_concurrently_with_thread_pass
    custom = Struct.new(:value)
    coder = JSON::Coder.new do |object|
      Thread.pass
      object.value
    end
    expected = '{"a":[{"b":[1]},2]}'
    results = run_concurrently(10, 200) do
      coder.dump({ a: [{ b: [custom.new(1)] }, custom.new(2)] })
    end
    assert_equal [expected], results.uniq
    assert_equal "[[]]", coder.dump([[]])
  end

  def test_dump_with_compaction_in_callback
    omit "GC compaction is not supported" unless GC.respond_to?(:verify_compaction_references)

    # An embedded State lives in its object's slot, so moving the object mid-dump must not
    # leave the generator with a stale pointer to it. With a JIT enabled (e.g.
    # --yjit-call-threshold=1), nothing else keeps the State object pinned during the callback.
    custom = Struct.new(:value)
    compact = false
    coder = JSON::Coder.new do |object|
      if compact
        compact = false
        compact_heap
      end
      object.value
    end
    30.times do
      assert_equal '[1,2,{"k":3}]', coder.dump([custom.new(1), custom.new(2), { "k" => custom.new(3) }])
    end
    compact = true
    assert_equal '[1,2,{"k":3}]', coder.dump([custom.new(1), custom.new(2), { "k" => custom.new(3) }])
  end

  def test_load_with_compaction_in_callback
    omit "GC compaction is not supported" unless GC.respond_to?(:verify_compaction_references)

    # Same as test_dump_with_compaction_in_callback, for the embedded ParserConfig.
    compact = false
    coder = JSON::Coder.new(on_load: ->(value) {
      if compact
        compact = false
        compact_heap
      end
      Integer === value ? value * 10 : value
    })
    30.times do
      assert_equal [10, 20, { "k" => 30 }], coder.load('[1, 2, {"k": 3}]')
    end
    compact = true
    assert_equal [10, 20, { "k" => 30 }], coder.load('[1, 2, {"k": 3}]')
  end

  def test_dump_concurrently_with_depth
    coder = JSON::Coder.new(depth: 1, max_nesting: 3)
    results = run_concurrently(10, 500) { coder.dump([[1]]) }
    assert_equal ["[[1]]"], results.uniq
    assert_raise(JSON::NestingError) { coder.dump([[[1]]]) }
  end

  def test_frozen_state_depth_unchanged
    state = JSON::State.new.freeze
    assert_equal "[[1]]", state.generate([[1]])
    assert_equal 0, state.depth

    ary = []
    ary << ary
    assert_raise(JSON::NestingError) { state.generate(ary) }
    assert_equal 0, state.depth

    results = run_concurrently(10, 500) { state.generate({ a: [1, { b: 2 }] }) }
    assert_equal ['{"a":[1,{"b":2}]}'], results.uniq
    assert_equal 0, state.depth
  end

  private

  def compact_heap
    GC.verify_compaction_references(expand_heap: true, toward: :empty)
  rescue NotImplementedError, ArgumentError
    # Some platforms don't support compaction, like in test_helper.rb
  end

  def run_concurrently(thread_count, iterations)
    threads = thread_count.times.map do
      Thread.new do
        Thread.current.report_on_exception = false
        Array.new(iterations) { yield }
      end
    end

    begin
      threads.flat_map(&:value)
    rescue
      threads.each do |thread|
        if thread.alive?
          thread.kill
          thread.join rescue nil
        end
      end

      raise
    end
  end
end
