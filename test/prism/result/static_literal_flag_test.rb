# frozen_string_literal: true

require_relative "../test_helper"

module Ruby::Prism
  class StaticLiteralFlagTest < TestCase
    def test_interpolation_literal_content
      parts = '#{begin "A" end}#{; "B"}#{value}#{"C" "D"}#{"E#{"F"}"}#{("G")}#{begin "H" ensure value end}'
      expected = [true, false, false, true, false, false, false]

      ['"%s"', ':"%s"', '%%x{%s}', '/%s/', '%%W[%s]', '%%I[%s]'].each do |format|
        source = format % parts
        result = Ruby::Prism.parse(source)
        assert_empty result.errors, source
        nodes = [result.statement]
        nodes << Ruby::Prism.load(source, Ruby::Prism.dump(source)).statement unless ENV["PRISM_BUILD_MINIMAL"]

        nodes.each do |node|
          node = node.elements.first if node.is_a?(ArrayNode)
          assert_equal expected, node.parts.map(&:literal_content?), source
          nested_string = node.parts[4].statements.body.first
          assert_predicate nested_string.parts.last, :literal_content?
        end
      end
    end

    def test_interpolated_heredoc_literal_content
      ["", "  "].each do |indent|
        ['<<~TEXT', '<<~TEXT "C"'].each do |expression|
          source = '/#{' + expression + '}#{value}/' + "\n" + indent + 'A#{begin "B" end}' + "\nTEXT\n"
          result = Ruby::Prism.parse(source)
          assert_empty result.errors, source
          assert_equal [!indent.empty?, false], result.statement.parts.map(&:literal_content?), source
        end
      end
    end

    def test_literal_content_split_by_a_heredoc
      array = Ruby::Prism.parse_statement(<<~'RUBY')
        [<<TEXT, /#{"A
        TEXT
        B"}#{value}/]
      RUBY
      assert_predicate array.elements.last.parts.first, :literal_content?
    end

    def test_whole_string_literal_content
      assert_literal_content(true, '"a" "b"')
      assert_literal_content(false, '"a#{"b"}"')
      assert_literal_content(false, '"a" "b#{"c"}"')
      assert_literal_content(false, '%x(a#{"b"})')

      ['TEXT', '`TEXT`'].each do |delimiter|
        opener = "<<~#{delimiter}\n"
        assert_literal_content(true, opener + "  a\n  b\nTEXT\n")
        assert_literal_content(true, opener + '  a#{begin "b" end}' + "\nTEXT\n")
        assert_literal_content(false, opener + 'a#{"b"}' + "\nTEXT\n")
        assert_literal_content(false, opener + '  a#{"b"}' + "\nzero indent\nTEXT\n")
        assert_literal_content(false, opener + '  a#{"b#{"c"}"}' + "\nTEXT\n")
        assert_literal_content(false, opener + '  a#@value' + "\nTEXT\n")
      end
    end

    def test_interpolated_strings_with_known_values
      [
        '/a#{"b" "c"}/', ':"a#{"b" "c"}"', ':"a#{"b#{"c"}"}"'
      ].each do |source|
        assert_static_literal(true, source)
      end
    end

    def test_regexp_with_nested_interpolation
      assert_static_literal(false, '/a#{"b#{"c"}"}/')
      assert_static_literal(false, <<~'RUBY')
        /#{<<OUTER}/
        #{<<INNER}
        INNER
        OUTER
      RUBY
    end

    def test_regexp_interpolating_a_dedented_heredoc
      assert_static_literal(true, <<~'RUBY')
        /#{<<~TEXT}/
          #{"x"}
        TEXT
      RUBY
      assert_static_literal(false, <<~'RUBY')
        /#{<<~TEXT}/
          #{"x#{"y"}"}
        TEXT
      RUBY
    end

    def test_interpolated_strings_with_unknown_values
      ['/a#{"b#{1}"}/', '/a#{1}/', ':"a#{"b#{1}"}"'].each do |source|
        assert_static_literal(false, source)
      end
    end

    def test_static_array_elements_and_hash_pairs
      {
        ':ab' => true, '/ab/' => true,
        ':"a#{"b"}"' => false, '/a#{"b"}/' => false, '/#{"b"}/o' => false,
        '[]' => false, '{}' => false, '1..2' => false
      }.each do |literal, expected|
        assert_static_literal(expected, "[#{literal}]")
        assert_static_literal(expected, "{#{literal} => 1}")
        assert_static_literal(expected, "{a: #{literal}}")
      end
    end

    def test_static_literal_on_a_container_and_its_element
      {
        '[1]' => [true, true],
        '[[1]]' => [false, true],
        '[:"a#{"b"}"]' => [false, true]
      }.each do |source, expected|
        array = Ruby::Prism.parse_statement(source)
        assert_equal expected, [array.static_literal?, array.elements.first.static_literal?], source
      end
    end

    def test_static_container_strings
      [false, true].each do |frozen|
        options = { frozen_string_literal: frozen }
        assert_equal frozen, Ruby::Prism.parse_statement('["a" "b"]', **options).static_literal?
        assert_equal frozen, Ruby::Prism.parse_statement('{a: "a" "b"}', **options).static_literal?
        assert_predicate Ruby::Prism.parse_statement('{"a" "b" => 1}', **options), :static_literal?
        refute_predicate Ruby::Prism.parse_statement('{"a#{"b"}" => 1}', **options), :static_literal?
        assert_equal frozen, Ruby::Prism.parse_statement("[<<~A]\n" + '  a#{"b"}' + "\nA\n", **options).static_literal?
      end
    end

    def test_forced_frozen_strings
      pair = Ruby::Prism.parse_statement('{"key" => "value"}', frozen_string_literal: false).elements.first
      condition = Ruby::Prism.parse_statement('case x; when "condition"; end', frozen_string_literal: false).conditions.first
      regexp = Ruby::Prism.parse_statement('/prefix#{"part"}/', frozen_string_literal: false)

      [pair.key, condition.conditions.first, regexp.parts.first, regexp.parts.last.statements.body.first].each do |string|
        assert_predicate string, :static_literal?, string.slice
        assert_predicate string, :frozen?, string.slice
        refute_predicate string, :mutable?, string.slice
      end

      assert_predicate pair.value, :mutable?
      refute_predicate pair.value, :frozen?
    end

    def test_interpolation_and_text_split_by_a_heredoc
      [':"a#{"b"}"', ':"a#@b"', '/a#{"b"}/', '/a#@b/'].each do |literal|
        assert_predicate Ruby::Prism.parse_statement(literal), :contains_interpolation?
      end
      assert_predicate Ruby::Prism.parse_statement('if /a#@b/ then end').predicate, :contains_interpolation?

      [':"a' + "\nA\nb\"", "/a\nA\nb/"].each do |literal|
        array = Ruby::Prism.parse("<<A; [#{literal}]").value.statements.body.last
        refute_predicate array.elements.first, :contains_interpolation?
        assert_predicate array, :static_literal?
      end
      match = Ruby::Prism.parse("<<A; if /a\nA\nb/ then end").value.statements.body.last.predicate
      refute_predicate match, :contains_interpolation?
    end

    def test_keyword_hash_symbol_keys
      [
        'f(a: value, :b => value)',
        "f(<<DOC, \"a\nDOC\nb\": value)",
        "f(<<DOC, :\"a\nDOC\nb\" => value, c: value)"
      ].each do |source|
        assert_predicate Ruby::Prism.parse_statement(source).arguments.arguments.last, :symbol_keys?, source
      end

      [
        'f("a#{"b"}": value, c: value)',
        'f(a: value, :"b#@c" => value)',
        'f("a" => value, b: value)',
        'f(**{}, a: value)',
        "f(<<DOC, \"a\nDOC\nb\": value, **kwargs)"
      ].each do |source|
        refute_predicate Ruby::Prism.parse_statement(source).arguments.arguments.last, :symbol_keys?, source
      end
    end

    def test_backtick_heredoc_with_frozen_string_literals
      array = Ruby::Prism.parse_statement(<<~RUBY)
        # frozen_string_literal: true
        [<<`COMMAND`]
        echo foo
        COMMAND
      RUBY

      refute_predicate array.elements.first, :static_literal?
      refute_predicate array, :static_literal?
    end

    def test_statement_separators_in_interpolation
      assert_static_literal(false, '"#{; "x"}"')
      assert_static_literal(false, ':"#{; "x"}"')
      assert_static_literal(false, '/#{; "x"}/')
      assert_static_literal(false, '/#{"#{; "x"}"}/')
      assert_static_literal(true, '"#{"x";}"')
      assert_static_literal(true, '"#{' + "\n" + '"x"}"')
    end

    private

    def assert_literal_content(expected, source)
      result = Ruby::Prism.parse(source)
      assert_empty result.errors, source
      assert_equal expected, result.statement.literal_content?, source
      refute_predicate result.statement, :static_literal? if result.statement.is_a?(InterpolatedXStringNode)
      unless ENV["PRISM_BUILD_MINIMAL"]
        assert_equal expected, Ruby::Prism.load(source, Ruby::Prism.dump(source)).statement.literal_content?, source
      end
    end

    def assert_static_literal(expected, source)
      ["", "# frozen_string_literal: true\n"].each do |magic_comment|
        node = Ruby::Prism.parse_statement("#{magic_comment}#{source}")
        assert_equal expected, node.static_literal?, "#{magic_comment}#{source}"
      end
    end
  end
end
