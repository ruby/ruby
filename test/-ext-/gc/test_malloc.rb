# frozen_string_literal: false
require 'test/unit'

class Test_GCMalloc < Test::Unit::TestCase
  MIB = 1024 * 1024

  def setup
    omit 'default GC only' unless GC.config[:implementation] == 'default'
    omit 'stress' if GC.stress
  end

  def assert_gc_params(env, source)
    assert_separately([env, '-W0', '-r-test-/gc/malloc'], source, timeout: 30)
  end

  def test_malloc_limit
    malloc_limit_min = 512 * MIB
    env = {'RUBY_GC_MALLOC_LIMIT' => malloc_limit_min.to_s}

    assert_gc_params(env, <<~RUBY)
      assert_equal #{malloc_limit_min}, Bug::GC::Malloc.malloc_limit
    RUBY
  end

  def test_malloc_limit_max
    malloc_limit_min = 8 * MIB
    malloc_limit_max = 16 * MIB
    oldmalloc_limit = 512 * MIB
    env = {
      'RUBY_GC_MALLOC_LIMIT' => malloc_limit_min.to_s,
      'RUBY_GC_MALLOC_LIMIT_MAX' => malloc_limit_max.to_s,
      'RUBY_GC_MALLOC_LIMIT_GROWTH_FACTOR' => '4.0',
      'RUBY_GC_OLDMALLOC_LIMIT' => oldmalloc_limit.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => oldmalloc_limit.to_s,
    }

    assert_gc_params(env, <<~RUBY)
      begin
        GC.start
        GC.disable
        Bug::GC::Malloc.allocate(64 * #{MIB})
        increase, limit = Bug::GC::Malloc.measure_growth

        assert_operator increase, :>, #{malloc_limit_min}
        assert_equal #{malloc_limit_max}, limit
      ensure
        GC.enable
        Bug::GC::Malloc.deallocate
      end
    RUBY
  end

  def test_malloc_limit_growth_factor
    malloc_limit_min = 16 * MIB
    malloc_limit_max = 256 * MIB
    malloc_limit_growth_factor = 2.0
    oldmalloc_limit = 512 * MIB
    env = {
      'RUBY_GC_MALLOC_LIMIT' => malloc_limit_min.to_s,
      'RUBY_GC_MALLOC_LIMIT_MAX' => malloc_limit_max.to_s,
      'RUBY_GC_MALLOC_LIMIT_GROWTH_FACTOR' => malloc_limit_growth_factor.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT' => oldmalloc_limit.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => oldmalloc_limit.to_s,
    }

    assert_gc_params(env, <<~RUBY)
      begin
        GC.start
        GC.disable
        Bug::GC::Malloc.allocate(64 * #{MIB})
        increase, limit = Bug::GC::Malloc.measure_growth

        assert_operator increase, :>, #{malloc_limit_min}
        assert_operator increase, :<, #{malloc_limit_max / malloc_limit_growth_factor}
        assert_equal increase * #{malloc_limit_growth_factor}, limit
      ensure
        GC.enable
        Bug::GC::Malloc.deallocate
      end
    RUBY
  end

  def test_oldmalloc_limit
    oldmalloc_limit_min = 512 * MIB
    env = {
      'RUBY_GC_OLDMALLOC_LIMIT' => oldmalloc_limit_min.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => oldmalloc_limit_min.to_s,
    }

    assert_gc_params(env, <<~RUBY)
      assert_equal #{oldmalloc_limit_min}, Bug::GC::Malloc.oldmalloc_limit
    RUBY
  end

  def test_oldmalloc_limit_max
    malloc_limit = 512 * MIB
    oldmalloc_limit_max = 16 * MIB
    oldmalloc_limit_growth_factor = 4.0
    env = {
      'RUBY_GC_MALLOC_LIMIT' => malloc_limit.to_s,
      'RUBY_GC_MALLOC_LIMIT_MAX' => malloc_limit.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT' => (8 * MIB).to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => oldmalloc_limit_max.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_GROWTH_FACTOR' => oldmalloc_limit_growth_factor.to_s,
      'RUBY_GC_HEAP_OLDOBJECT_LIMIT_FACTOR' => '1000',
    }

    assert_gc_params(env, <<~RUBY)
      begin
        GC.start
        initial_limit = Bug::GC::Malloc.oldmalloc_limit
        GC.disable
        Bug::GC::Malloc.allocate(64 * #{MIB})
        GC.enable
        2.times { GC.start(full_mark: false) }

        assert_equal :oldmalloc, GC.latest_gc_info(:major_by)
        assert_equal [initial_limit * #{oldmalloc_limit_growth_factor}, #{oldmalloc_limit_max}].min,
                     Bug::GC::Malloc.oldmalloc_limit
      ensure
        GC.enable
        Bug::GC::Malloc.deallocate
      end
    RUBY
  end

  def test_oldmalloc_limit_growth_factor
    malloc_limit = 512 * MIB
    oldmalloc_limit_growth_factor = 2.0
    env = {
      'RUBY_GC_MALLOC_LIMIT' => malloc_limit.to_s,
      'RUBY_GC_MALLOC_LIMIT_MAX' => malloc_limit.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT' => (16 * MIB).to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => (256 * MIB).to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_GROWTH_FACTOR' => oldmalloc_limit_growth_factor.to_s,
      'RUBY_GC_HEAP_OLDOBJECT_LIMIT_FACTOR' => '1000',
    }

    assert_gc_params(env, <<~RUBY)
      begin
        GC.start
        initial_limit = Bug::GC::Malloc.oldmalloc_limit
        GC.disable
        Bug::GC::Malloc.allocate(64 * #{MIB})
        GC.enable
        2.times { GC.start(full_mark: false) }

        assert_equal :oldmalloc, GC.latest_gc_info(:major_by)
        assert_equal initial_limit * #{oldmalloc_limit_growth_factor}, Bug::GC::Malloc.oldmalloc_limit
      ensure
        GC.enable
        Bug::GC::Malloc.deallocate
      end
    RUBY
  end

  def test_gc_swept_frees_reduce_malloc_increase_during_lazy_sweep
    malloc_limit = 8 * MIB
    env = {
      'RUBY_GC_MALLOC_LIMIT' => malloc_limit.to_s,
      'RUBY_GC_MALLOC_LIMIT_MAX' => malloc_limit.to_s,
      'RUBY_GC_OLDMALLOC_LIMIT' => (1024 * MIB).to_s,
      'RUBY_GC_OLDMALLOC_LIMIT_MAX' => (1024 * MIB).to_s,
      'RUBY_GC_HEAP_OLDOBJECT_LIMIT_FACTOR' => '1000',
    }

    # Ruby 4.0 lets lazy-sweep frees reduce malloc_increase before deciding
    # whether another malloc GC is needed. Keep the child free of test/unit's
    # boot allocations to make the sweep window deterministic.
    assert_in_out_err([env, '-W0', '-r-test-/gc/malloc'], <<~RUBY, ['sweeping:0:5000'], [])
      begin
        GC.disable
        strings = Array.new(10_000) { String.new(capacity: 4096) }
        kept = strings.each_slice(2).map(&:first)
        strings = nil
        GC.enable

        GC.start(immediate_sweep: false)
        state = GC.latest_gc_info(:state)
        count = GC.count
        Bug::GC::Malloc.allocate(#{malloc_limit * 2})
        puts "\#{state}:\#{GC.count - count}:\#{kept.length}"
      ensure
        GC.enable
        Bug::GC::Malloc.deallocate
      end
    RUBY
  end
end
