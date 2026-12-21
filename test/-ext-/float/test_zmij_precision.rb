# frozen_string_literal: false
require 'test/unit'
require '-test-/float'
require_relative '../../lib/float_precision'

class TestZmijPrecision < Test::Unit::TestCase
  def test_certifies_significant_digits
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_precision)
    [0.1, -0.1, 1e-200, Float::MIN, 0.0.next_float, Float::MAX].each do |value|
      [19, 34, 50].each do |precision|
        assert_equal(FloatPrecision.exact_digits(value, precision), Bug::Float.zmij_precision(value, precision),
                     [value, precision].inspect)
      end
    end
  end

  def test_leaves_uncertain_rounding_to_exact_path
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_precision)
    value = Float('-0x1.3fbcd022f62cdp+2')
    assert_nil(Bug::Float.zmij_precision(value, 50))
  end

  def test_unsupported_values_and_precisions
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_precision)
    [0.0, -0.0, Float::INFINITY, -Float::INFINITY, Float::NAN].each do |value|
      assert_nil(Bug::Float.zmij_precision(value, 50))
    end
    [0, 18, 51, 200, 2**31 - 1].each do |precision|
      assert_nil(Bug::Float.zmij_precision(0.1, precision))
    end
  end

  def test_exact_rounding_at_boundaries
    omit "requires binary64" unless Bug::Float.respond_to?(:zmij_precision)
    FloatPrecision.each_rounding_boundary do |value, precision|
      if actual = Bug::Float.zmij_precision(value, precision)
        assert_equal(FloatPrecision.exact_digits(value, precision), actual, [value, precision].inspect)
      end
    end
  end
end
