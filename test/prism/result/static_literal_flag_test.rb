# frozen_string_literal: true

require_relative "../test_helper"

module Ruby::Prism
  class StaticLiteralFlagTest < TestCase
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

    def assert_static_literal(expected, source)
      ["", "# frozen_string_literal: true\n"].each do |magic_comment|
        node = Ruby::Prism.parse_statement("#{magic_comment}#{source}")
        assert_equal expected, node.static_literal?, "#{magic_comment}#{source}"
      end
    end
  end
end
