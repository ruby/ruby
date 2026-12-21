# frozen_string_literal: true

module FloatPrecision
  # Round the exact magnitude to the given number of significant decimal digits.
  # The result represents coefficient * 10**exponent.
  def self.exact_digits(value, precision)
    value = value.to_r.abs
    exponent = value.numerator.to_s.length - value.denominator.to_s.length
    exponent -= 1 if value < 10**exponent
    exponent -= precision - 1
    digits = (value / 10**exponent).round(half: :even)
    if digits == 10**precision
      digits /= 10
      exponent += 1
    end
    [digits, exponent]
  end

  def self.each_rounding_boundary
    values = [0.0.next_float, Float::MIN, Float::MAX]
    [-300, -20, -4, 0, 1, 20, 49, 50, 300].each do |exponent|
      value = Float("1e#{exponent}")
      values.concat([value.prev_float, value, value.next_float])
    end
    # Odd significands at exponent -50 give exact halfway cases at 50 digits.
    [1, 3, 5, 7].each do |offset|
      value = Math.ldexp((2**52 + offset).to_f, -50)
      values.concat([value.prev_float, value, value.next_float])
    end
    (values + values.map {|value| -value}).each do |value|
      (19..50).each {|precision| yield value, precision}
    end
  end
end
