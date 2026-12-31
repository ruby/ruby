# frozen_string_literal: true
require "rbconfig/sizeof"

# Exercise both record widths with the same numeric inputs.
module SortPatterns
  def self.each
    rng = Random.new(42)
    range = RbConfig::LIMITS["FIXNUM_MIN"]..RbConfig::LIMITS["FIXNUM_MAX"]
    # Networks through 16, merged networks through 64, then sampled partitions.
    [*0..66, 154, 155, 850, 851, 5179].each do |n|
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

    # A non-decreasing run of n records from random steps below max.
    run = ->(n, max, key = 0) { Array.new(n) { key += rng.rand(max) } }

    # Merged networks skip records in order already, in either direction.
    yield (0...48).to_a
    yield 48.downto(1).to_a
    yield Array.new(60, 7)
    # One random number yields three samples below 2**16 records. The run
    # is too short to keep, and is sorted again with what follows.
    yield run[260, 1000, 1 << 50] + Array.new(70_000) { rng.rand(1 << 40) }

    # Clusters of one to three outliers inside a run, in both directions.
    a = (0...6000).map {|i| i * 4 }
    20.step(a.size - 4, 47).with_index do |at, k|
      a[at, k % 3 + 1] = Array.new(k % 3 + 1) { rng.rand(-100..30_000) }
    end
    yield a
    yield a.reverse
    # Too many outliers end the run.
    yield (0...3000).map {|i| i % 1000 < 900 || i.odd? ? i : rng.rand(3000) }
    # A run found by probing among unordered records.
    noise = Array.new(6000) { rng.rand(range) }
    yield noise.take(3000) + run[5000, 1 << 40] + noise.drop(3000)

    # A plateau that turns into a descent, or resumes the ascent.
    yield Array.new(100, 500) + 499.downto(0).to_a + Array.new(70, 0) + (1..600).to_a
    yield (0...900).map {|i| i / 300 } + 400.downto(0).flat_map {|i| [i, i] } + 300.downto(0).to_a

    # Short runs merge with a test of the bounds at every step.
    yield (0...200).map {|i| i * 3 } + (0...50).map {|i| i * 12 + 1 }
    yield (0...50).map {|i| i * 12 + 1 } + (0...200).map {|i| i * 3 }
    # Dense merges of long runs from either end, with ties across the runs.
    yield (0...6000).partition(&:even?).flatten
    yield (0...5000).map {|i| i / 3 } + (0...1500).map {|i| i + 200 }
    yield (0...1500).map {|i| i * 2 } + (0...5000).map {|i| i / 2 }
    # Long stretches from one run at a time, which gallop.
    blocks = Array.new(800) {|i| i / 400 * 2000 + 1000 }
    yield (0...4000).to_a + blocks
    yield blocks + (0...4000).to_a
    # Runs that overlap at one end only.
    yield (1000...4000).to_a + (0...2000).to_a
    yield (0...2000).to_a + (1500...5000).to_a + (4000...9000).to_a
    # Runs of uneven lengths, some too short to merge on their own.
    yield [700, 40, 300, 1200, 9, 500, 64, 2000, 130].flat_map {|n| run[n, 1 << 30, -(1 << 38)] }

    # A short run against a long one: scattered closely or widely, partly
    # between two of its records, around its last records, beyond either end.
    long = (0...9000).map {|i| i * 300 }
    last = long[-2]
    [
      run[120, 450],
      run[120, 45_000],
      run[40, 6000] + run[60, 2, 1_200_001] + run[40, 6000, 1_500_000],
      [-5, 100, 100, 100, 400] + run[100, 20_000, 1000] +
        [last - 100, last + 100, last + 100, last + 100, last + 400],
      run[120, 2, 2_700_000],
      run[120, 2, -500],
    ].each do |short|
      yield short + long
      yield long + short
    end

    # Few distinct keys, as unordered records and as runs to merge.
    yield Array.new(5000) { rng.rand(3) }
    yield Array.new(8) { run[1200, 2] }.flatten
    yield Array.new(8) {|k| Array.new(1200) {|i| (i + k) / 300 } }.flatten
  end
end
