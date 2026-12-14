# frozen_string_literal: false
require 'test/unit'
require '-test-/regexp'

class Test_RegexpMatchAt < Test::Unit::TestCase
  def test_match_at
    assert_equal([1, [[1, 3], [2, 3]]], Bug::Regexp.match_at(/a(b)/, "xab", 0, 1))
    assert_equal([-1, []], Bug::Regexp.match_at(/a(b)/, "xab", 0, 0))
    assert_equal([0, [[0, 1], nil]], Bug::Regexp.match_at(/\Ab|(c)/, "xab", 2, 0))
    assert_equal([-1, []], Bug::Regexp.match_at(/\Ab/, "xab", 0, 2))
    assert_equal([-1, []], Bug::Regexp.match_at(/(?<=a)b/, "xab", 2, 0))
    assert_equal([-1, []], Bug::Regexp.match_at(/a/, "a", 0, 2))
    assert_equal([-1, []], Bug::Regexp.match_at(/a/, "a", 2, 0))
  end

  def test_search_from
    assert_equal([3, [[3, 4]]], Bug::Regexp.search_from(/b/, "abab", 0, 2))
    assert_equal([1, [[1, 2]]], Bug::Regexp.search_from(/b/, "abab", 2, 0))
    assert_equal([0, [[0, 1]]], Bug::Regexp.search_from(/\Aa/, "abab", 2, 0))
    assert_equal([-1, []], Bug::Regexp.search_from(/\Ab/, "abab", 0, 1))
    assert_equal([-1, []], Bug::Regexp.search_from(/x/, "abab", 0, 0))
    assert_equal([3, [[3, 6]]], Bug::Regexp.search_from(/う/, "あいう", 3, 0))
  end

  def test_last_match_unchanged
    "x" =~ /x/
    Bug::Regexp.search_from(/b/, "abab", 0, 0)
    Bug::Regexp.match_at(/a/, "abab", 0, 0)
    assert_equal("x", $~[0])
  end
end
