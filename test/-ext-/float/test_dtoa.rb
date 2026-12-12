# frozen_string_literal: false
require 'test/unit'
require '-test-/float'

class TestFloatDtoa < Test::Unit::TestCase
  def test_fixed_zero_avoids_writer
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_fixed_work)
    [1e-100, -1e-100, Float::MIN, 0.0.next_float].each do |value|
      assert_equal([0, nil], Bug::Float.zmij_fixed_work(value, 50), value.inspect)
    end
  end

  def test_fixed_small_integer_avoids_writer
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_fixed_work)
    [1.0, -1200.0, (2**53 - 1).to_f].each do |value|
      assert_equal([0, nil], Bug::Float.zmij_fixed_work(value, 1000))
    end
    assert_equal([1, 0], Bug::Float.zmij_fixed_work((2**53).to_f, 1000))
  end

  def test_fixed_zero_keeps_rounding_boundary
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_fixed_work)
    [5e-51.prev_float, 5e-51, 5e-51.next_float].each do |value|
      assert_equal([1, 50], Bug::Float.zmij_fixed_work(value, 50), value.inspect)
    end
    assert_equal([1, 0], Bug::Float.zmij_fixed_work(0.5, 0))
  end

  def test_fixed_avoids_excess_precision
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_fixed_work)
    [
      [0.0, 1000, 0], [-0.0, 1000, 0],
      [1.25, 1000, 2], [-1.25, 1000, 2], [1.375, 1, 1],
      [0.1, 54, 54], [0.1, 55, 55], [0.1, 56, 55], [0.1, 1000, 55],
      [Float::MAX, 1000, 0], [Float::MIN, 1000, 1000], [Float::MIN, 2000, 1022],
      [0.0.next_float, 2000, 1074], [0.0.next_float * 2, 2000, 1073],
    ].each do |value, requested, maximum|
      assert_equal([1, maximum], Bug::Float.zmij_fixed_work(value, requested), [value, requested].inspect)
    end
  end
end
