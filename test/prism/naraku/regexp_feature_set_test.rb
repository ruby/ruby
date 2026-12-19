# frozen_string_literal: true

require_relative "../test_helper"

return unless Ruby::Prism::TestCase.naraku?

module Ruby::Prism
  class RegexpFeatureSetTest < TestCase
    def test_nul_in_magic_comment_value
      ["strict_escapes", "4.1", "none"].each do |value|
        value.length.times do |index|
          invalid = value.dup
          invalid[index] = "\0"
          result = Ruby::Prism.parse("# regexp_feature_set: #{invalid}\n")

          assert_predicate result, :success?
          assert_equal [:invalid_magic_comment_value], result.warnings.map(&:type), "regexp_feature_set: #{invalid.inspect}"
        end
      end
    end

    def test_regexp_feature_set
      assert_regexp_feature_set ["strict_escapes"], "strict_escapes"
      assert_regexp_feature_set ["strict_escapes", "strict_assertion_quantifiers", "class_sets", "strict_class_ranges"], "4.1"
      assert_regexp_feature_set [], "none"
      assert_regexp_feature_set ["strict_assertion_quantifiers", "class_sets", "strict_class_ranges"], "4.1,-strict_escapes"
      assert_regexp_feature_set ["strict_escapes"], "-strict_escapes,strict_escapes"
      assert_regexp_feature_set [], "strict_escapes,-strict_escapes"
      assert_regexp_feature_set ["strict_escapes", "class_sets"], "none,class_sets,possessive_intervals,strict_escapes"
      assert_regexp_feature_set ["strict_escapes"], "strict_escapes,none"
      assert_regexp_feature_set ["strict_escapes"], "strict_escapes", key: "Regexp-Feature-Set"
      assert_regexp_feature_set ["strict_escapes"], "\"strict_escapes\""
      assert_regexp_feature_set ["strict_escapes"], "strict_escapes", comment: "# -*- regexp_feature_set: %s -*-"
    end

    def test_regexp_feature_set_invalid_value
      ["", "Strict_Escapes", "strict_escapes,", ",strict_escapes", "strict_escapes,,class_sets", "strict_escapes, class_sets", "-", "-none", "-4.1", "4.0", "4.1.0", "latest", "unknown"].each do |value|
        result = assert_regexp_feature_set [], "\"#{value}\""
        warnings = result.warnings.select { |warning| warning.type == :invalid_magic_comment_value }
        assert_equal ["invalid value for regexp_feature_set: #{value}"], warnings.map(&:message)
        assert_equal [:verbose], warnings.map(&:level)
      end

      result = assert_regexp_feature_set ["strict_escapes"], "strict_escapes", comment: "# regexp_feature_set: %s\n# regexp_feature_set: unknown"
      assert_equal 1, result.warnings.count { |warning| warning.type == :invalid_magic_comment_value }
    end

    def test_regexp_feature_set_after_tokens
      ["strict_escapes", "unknown"].each do |value|
        result = assert_regexp_feature_set [], value, comment: "1\n# regexp_feature_set: %s"
        assert_equal ["'regexp_feature_set' is ignored after any tokens"], result.warnings.select { |warning| warning.type == :ignored_regexp_feature_set }.map(&:message)
        assert_not_include result.warnings.map(&:type), :invalid_magic_comment_value
      end
    end

    def test_regexp_feature_set_in_interpolated_regexp
      result = Ruby::Prism.parse("# regexp_feature_set: strict_escapes\n/\\q\#{\"a\"}/")
      assert_equal ["unknown escape sequence: /\\q/"], result.errors.map(&:message)

      result = Ruby::Prism.parse("# regexp_feature_set: strict_escapes\n/a\#{x}\\q/")
      assert_equal ["unknown escape sequence: /\\q/"], result.errors.map(&:message)

      result = Ruby::Prism.parse("# regexp_feature_set: strict_escapes\n/\#{\"\\\\q\"}/")
      assert_equal ["unknown escape sequence: /\\q/"], result.errors.map(&:message)
      assert_empty Ruby::Prism.parse("/\#{\"\\\\q\"}/").errors
    end

    private

    # The patterns that are errors only under a switch, or only without it.
    REGEXP_FEATURE_SET_PATTERNS = {
      "strict_escapes" => ['/\q/', true],
      "strict_assertion_quantifiers" => ['/\b*/', true],
      "class_sets" => ['/[a--b]/', false],
      "strict_class_ranges" => ['/[[a]-z]/', true]
    }

    # Assert that the magic comment with the given value turns on exactly the
    # given switches of REGEXP_FEATURE_SET_PATTERNS, and return the result of
    # parsing it.
    def assert_regexp_feature_set(expected, value, key: "regexp_feature_set", comment: "# #{key}: %s")
      source = "#{format(comment, value)}\n#{REGEXP_FEATURE_SET_PATTERNS.values.map(&:first).join("\n")}\n"
      result = Ruby::Prism.parse(source)

      actual = REGEXP_FEATURE_SET_PATTERNS.filter_map do |name, (pattern, error_under_switch)|
        error = result.errors.any? { |error| error.message.end_with?(pattern) }
        name if error == error_under_switch
      end

      assert_equal expected.sort, actual.sort, "#{key}: #{value.inspect}"
      result
    end
  end
end
