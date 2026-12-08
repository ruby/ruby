# frozen_string_literal: false
require 'test/unit'
require '-test-/float'

class TestFloatDtoa < Test::Unit::TestCase
  def test_fixed_small_integer_avoids_writer
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_fixed_work)
    [1.0, -1200.0, (2**53 - 1).to_f].each do |value|
      assert_equal([0, nil], Bug::Float.zmij_fixed_work(value, 1000))
    end
    assert_equal([1, 1000], Bug::Float.zmij_fixed_work((2**53).to_f, 1000))
  end
end
