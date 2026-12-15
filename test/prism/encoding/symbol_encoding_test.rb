# frozen_string_literal: true

return if RUBY_ENGINE != "ruby"

require_relative "../test_helper"

module Ruby::Prism
  class SymbolEncodingTest < TestCase
    each_encoding do |encoding|
      define_method(:"test_symbols_#{encoding.name}") do
        assert_symbols(encoding)
      end

      define_method(:"test_escapes_#{encoding.name}") do
        assert_escapes(encoding)
      end
    end

    def test_label_encoding_before_unicode_character_literal
      self.class.each_encoding([Encoding::IBM850, Encoding::ASCII_8BIT]) do |encoding|
        byte = "\x8A".b.force_encoding(encoding)
        next unless byte.valid_encoding?

        result = Ruby::Prism.parse("{'#{byte}':?\\u3042, ascii:?\\u3042}", encoding: encoding)
        assert_predicate result, :success?, encoding.name

        quoted, bare = result.statement.elements
        assert_equal byte, quoted.key.unescaped
        refute_predicate quoted.key, :forced_utf8_encoding?
        assert_predicate bare.key, :forced_us_ascii_encoding?
        assert_predicate quoted.value, :forced_utf8_encoding?
      end
    end

    def test_quoted_symbol_encoding_in_interpolation
      result = Ruby::Prism.parse(<<~'RUBY')
        # encoding: US-ASCII
        <<~TEXT
          #{:"\240"} #{:"\u3042"}
        TEXT
      RUBY

      assert_predicate result, :success?
      binary, utf8 = result.value.breadth_first_search_all { |node| node.is_a?(SymbolNode) }
      assert_predicate binary, :forced_binary_encoding?
      assert_predicate utf8, :forced_utf8_encoding?
    end

    def test_escaped_hash_pattern_locals
      source = 'case value; in {"\d":, "\u3042":}; [d, あ]; end'
      result = Ruby::Prism.parse(source)
      assert_predicate result, :success?
      assert_equal [:d, :あ], result.value.locals
      clause = result.statement.conditions.first
      targets = clause.pattern.elements.map { |assoc| assoc.value.value }
      assert_equal [:d, :あ], targets.map(&:name)
      assert_equal ['\d', '\u3042'], targets.map(&:slice)
      assert_equal [:d, :あ], clause.statements.body.first.elements.map(&:name)
      assert(clause.statements.body.first.elements.all? { |node| node.is_a?(LocalVariableReadNode) })
    end

    def test_hash_pattern_local_must_use_the_source_encoding
      source = 'value => {"\u3042":}'
      ["ASCII-8BIT", "US-ASCII", "Windows-31J"].each do |encoding|
        result = Ruby::Prism.parse(source, encoding: encoding)
        assert_equal [:pattern_hash_key_locals], result.errors.map(&:type)
        assert_empty result.value.locals
        assert_equal '"\u3042":', result.errors.first.location.slice
        assert_predicate Ruby::Prism.parse('value => {"\u3042": target}', encoding: encoding), :success?
        assert_equal [:a], Ruby::Prism.parse('value => {"\u0061":}', encoding: encoding).value.locals
      end

      source = 'value => {"\xFF":}'
      assert_equal ["\xFF".b.to_sym], Ruby::Prism.parse(source, encoding: "ASCII-8BIT").value.locals
      assert_equal [:pattern_hash_key_locals], Ruby::Prism.parse(source, encoding: "US-ASCII").errors.map(&:type)

      result = Ruby::Prism.parse('value => {"\x82\xA0":}', encoding: "Windows-31J")
      assert_predicate result, :success?
      assert_equal ["あ".encode("Windows-31J").to_sym], result.value.locals
    end

    def test_escaped_hash_pattern_capture_names
      assert_equal [:pattern_capture_duplicate], Ruby::Prism.parse('value => [d, {"\x64":}]').errors.map(&:type)
      assert_predicate Ruby::Prism.parse('value => [prior, _x, {"\x5fx":} | nil]'), :success?
      errors = Ruby::Prism.parse('value => {"\x5f1":}').errors
      assert_equal [:parameter_numbered_reserved], errors.map(&:type)
      assert_equal "_1 is reserved for numbered parameters", errors.first.message
      assert_equal '\x5f1', errors.first.location.slice
    end

    def test_quoted_symbol_across_a_pending_heredoc
      [%(<<H; :"\\324\nH\n "), %(<<H; {"\nH\n\\324": 1})].each do |source|
        errors = Ruby::Prism.parse(source, encoding: "UTF-8").errors
        assert_equal [:invalid_symbol], errors.map(&:type)
      end
      errors = Ruby::Prism.parse(%(<<H; :"\xFF\nH\n ").b, encoding: "UTF-8").errors
      assert_equal [:invalid_multibyte_character], errors.map(&:type)

      source = %(<<H; :"\\xC3\\\nH\n\\xA9")
      result = Ruby::Prism.parse(source, encoding: "UTF-8")
      assert_predicate result, :success?
      assert_equal ["\\xC3\\", "\\xA9"], result.value.statements.body.last.parts.map(&:slice)

      assert_predicate Ruby::Prism.parse(%(<<H; :"\\324\nH\n "), encoding: "ASCII-8BIT"), :success?
      ['#{value}', '#{""}'].each do |interpolation|
        assert_predicate Ruby::Prism.parse(%(<<H; :"\\324\nH\n#{interpolation}"), encoding: "UTF-8"), :success?
      end
    end

    def test_invalid_static_symbol_array_elements
      ["%I[\\xC0]", "%I[valid \\xC0]", "%I[\\xC0 valid]", "%I[\\xC0\\xAF]"].each do |expression|
        source = "# encoding: UTF-8\nif false\n#{expression}\nend"
        result = Ruby::Prism.parse(source)

        assert_equal [:invalid_symbol], result.errors.map(&:type), expression
        assert_match(/\\xC0/, result.errors.first.location.slice)
      end
    end

    def test_symbol_array_element_across_a_pending_heredoc
      ["", " next"].each do |suffix|
        source = "<<H; %I[before \\xC3\\\nH\n\\xA9#{suffix}]"
        result = Ruby::Prism.parse(source, encoding: "UTF-8")
        assert_equal [:invalid_symbol], result.errors.map(&:type)
        assert_equal '\xA9', result.errors.first.location.slice
        assert_predicate Ruby::Prism.parse(source, encoding: "ASCII-8BIT"), :success?
      end

      ['\xC3\xA9', '#{value}\xA9'].each do |tail|
        source = "<<H; %I[word\\\nH\n#{tail}]"
        assert_predicate Ruby::Prism.parse(source, encoding: "UTF-8"), :success?
      end
    end

    def test_invalid_bytes_in_dynamic_symbol_array_elements
      ['%I[\xC0#{x}]', '%I[#{x}\xC0]'].each do |expression|
        assert_predicate Ruby::Prism.parse("# encoding: UTF-8\n#{expression}"), :success?
      end
    end

    def test_symbol_array_element_encodings
      ["binary", "us-ascii"].each do |encoding|
        result = Ruby::Prism.parse("# encoding: #{encoding}\n%I[\\xC0 \\u3042 ascii]")
        assert_predicate result, :success?
        binary, utf8, ascii = result.statement.elements
        assert_equal [0xC0], binary.unescaped.bytes
        assert_equal encoding == "us-ascii", binary.forced_binary_encoding?
        assert_predicate utf8, :forced_utf8_encoding?
        assert_predicate ascii, :forced_us_ascii_encoding?
      end
    end

    private

    def expected_encoding(source)
      eval(source).encoding
    end

    def actual_encoding(source, encoding)
      result = Ruby::Prism.parse(source)

      if result.success?
        symbol = result.statement

        if symbol.forced_utf8_encoding?
          Encoding::UTF_8
        elsif symbol.forced_binary_encoding?
          Encoding::ASCII_8BIT
        elsif symbol.forced_us_ascii_encoding?
          Encoding::US_ASCII
        else
          encoding
        end
      else
        raise SyntaxError.new(result.errors.map(&:message).join("\n"))
      end
    end

    def assert_symbols(encoding)
      [:a, :ą, :+].each do |symbol|
        source = "# encoding: #{encoding.name}\n#{symbol.inspect}"

        expected =
          begin
            expected_encoding(source)
          rescue SyntaxError => error
            if error.message.include?("invalid multibyte")
              "invalid multibyte"
            else
              raise
            end
          end

        actual =
          begin
            actual_encoding(source, encoding)
          rescue SyntaxError => error
            if error.message.include?("invalid multibyte")
              "invalid multibyte"
            else
              raise
            end
          end

        assert_equal expected, actual
      end
    end

    def assert_escapes(encoding)
      escapes = ["\\x00", "\\x7F", "\\x80", "\\xFF", "\\u{00}", "\\u{7F}", "\\u{80}", "\\M-\\C-?"]
      escapes = escapes.concat(escapes.product(escapes).map(&:join))

      escapes.each do |escaped|
        source = "# encoding: #{encoding.name}\n:\"#{escaped}\""

        expected =
          begin
            expected_encoding(source)
          rescue SyntaxError => error
            if error.message.include?("UTF-8 mixed within")
              error.message[/UTF-8 mixed within .+? source/]
            elsif error.message.include?("invalid symbol")
              "invalid symbol"
            else
              raise
            end
          end

        actual =
          begin
            actual_encoding(source, encoding)
          rescue SyntaxError => error
            if error.message.include?("mixed")
              error.message.split("\n", 2).first
            elsif error.message.include?("invalid symbol")
              "invalid symbol"
            else
              raise
            end
          end

        assert_equal expected, actual
      end
    end
  end
end
