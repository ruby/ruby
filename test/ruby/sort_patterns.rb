# frozen_string_literal: true
require "rbconfig/sizeof"

# Exercise both record widths with the same numeric inputs.
module SortPatterns
  def self.each
    rng = Random.new(42)
    range = RbConfig::LIMITS["FIXNUM_MIN"]..RbConfig::LIMITS["FIXNUM_MAX"]
    # Networks through 16, paired networks through 32, then sampled partitions.
    [*0..33, 154, 155, 850, 851, 5179].each do |n|
      yield Array.new(n) { rng.rand(range) }
      yield Array.new(n) { rng.rand(-4..4) }
    end

    a = (0...1024).to_a
    yield a
    yield a.reverse
    yield a.rotate(341)
    yield a.map {|i| i % 128 }
    yield a.partition(&:even?).flatten
    yield a.take(1000) + a.last(24).shuffle(random: rng)
    # A short burst of high outliers, followed by the original run.
    a[250, 4] = [3000, 3001, 3002, 3003]
    yield a
    yield a.reverse
  end
end
