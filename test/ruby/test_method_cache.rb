# frozen_string_literal: true
require 'test/unit'

class TestMethodCache < Test::Unit::TestCase
  def test_undef
    # clear same
    c0 = Class.new do
      def foo; end
      undef foo
    end

    assert_raise(NoMethodError) do
      c0.new.foo
    end

    c0.class_eval do
      def foo; :ok; end
    end

    assert_equal :ok, c0.new.foo
  end

  def test_undef_with_subclasses
    # with subclasses
    c0 = Class.new do
      def foo; end
      undef foo
    end

    _c1 = Class.new(c0)

    assert_raise(NoMethodError) do
      c0.new.foo
    end

    c0.class_eval do
      def foo; :ok; end
    end

    assert_equal :ok, c0.new.foo
  end

  def test_undef_with_subclasses_complicated
    c0 = Class.new{ def foo; end }
    c1 = Class.new(c0){ undef foo }
    c2 = Class.new(c1)
    c3 = Class.new(c2)
    _c4 = Class.new(c3)

    assert_raise(NoMethodError) do
      c3.new.foo
    end

    c2.class_eval do
      def foo; :c2; end
    end

    assert_raise(NoMethodError) do
      c1.new.foo
    end

    assert_equal :c2, c3.new.foo
  end

  def test_negative_cache_with_and_without_subclasses
    c0 = Class.new{}
    c1 = Class.new(c0){}
    c0.new.foo rescue nil
    c1.new.foo rescue nil
    c1.module_eval{ def foo = :c1 }
    c0.module_eval{ def foo = :c0 }

    assert_equal :c0, c0.new.foo
  end

  def test_redefinition_after_warmup
    assert_separately([], <<~'RUBY')
      c0 = Class.new { def foo = :old; def bar = :old }
      c1 = Class.new(c0)
      Class.new(c1)
      Process.warmup

      call_foo = ->(o) { o.foo }
      assert_equal :old, call_foo.(c1.new)
      EnvUtil.suppress_warning { c0.class_eval { def foo = :new } }
      assert_equal :new, call_foo.(c1.new)

      call_bar = ->(o) { o.bar }
      assert_equal :old, call_bar.(c1.new)
      c1.class_eval { def bar = :shadowed }
      assert_equal :shadowed, call_bar.(c1.new)
    RUBY
  end

  def test_leaf_class_caches_after_warmup
    assert_separately([], <<~'RUBY')
      base = Class.new { def foo = :base; def bar(a, b = 1) = [a, b]; def method_missing(*) = :missing }
      leaf = Class.new(base)
      obj = leaf.new
      call_foo = ->(o) { o.foo }
      call_bar = ->(o) { o.bar(1) }
      call_baz = ->(o) { o.baz }
      assert_equal :base, call_foo.(obj)
      assert_equal [1, 1], call_bar.(obj)
      assert_equal :missing, call_baz.(obj)
      assert_not_respond_to obj, :baz
      Process.warmup

      assert_equal [1, 2], obj.bar(1, 2)
      assert_equal [1, 1], call_bar.(obj)
      leaf.class_eval { def foo = :leaf; def baz = :baz }
      assert_equal :leaf, call_foo.(obj)
      assert_equal :baz, call_baz.(obj)
      assert_respond_to obj, :baz
      leaf.class_eval { remove_method :foo }
      assert_equal :base, call_foo.(obj)
      leaf.class_eval { undef_method :foo }
      assert_equal :missing, call_foo.(obj)
      leaf.class_eval { def foo = :again }
      assert_equal :again, call_foo.(obj)
      assert_equal [1, 1], call_bar.(obj)
      assert_equal [1, 2], obj.bar(1, 2)
    RUBY
  end

  def test_singleton_caches_after_warmup
    assert_separately([], <<~'RUBY')
      $VERBOSE = nil
      obj = Object.new
      def obj.foo = :old
      call_foo = ->(o) { o.foo }
      call_to_s = ->(o) { o.to_s }
      assert_equal :old, call_foo.(obj)
      call_to_s.(obj)
      Process.warmup

      def obj.foo = :new
      def obj.to_s = "custom"
      assert_equal :new, call_foo.(obj)
      assert_equal "custom", call_to_s.(obj)
      obj.singleton_class.send(:remove_method, :to_s)
      assert_not_equal "custom", call_to_s.(obj)
    RUBY
  end

  def test_caches_after_warmup_survive_compaction_and_rewarmup
    assert_separately([], <<~'RUBY')
      $VERBOSE = nil
      klasses = Array.new(50) { |i| Class.new { define_method(:v) { i }; def w(a, k: 0) = a + k } }
      objs = klasses.map(&:new)
      call_v = ->(o) { o.v }
      call_w = ->(o) { o.w(1) }
      objs.each { |o| call_v.(o); call_w.(o) }
      Process.warmup

      objs.each_with_index do |o, i|
        assert_equal 3, o.w(1, k: 2)
        klasses[i].class_eval { define_method(:v) { -i } } if i.even?
      end
      GC.verify_compaction_references(expand_heap: true, toward: :empty)
      objs.each_with_index do |o, i|
        assert_equal(i.even? ? -i : i, call_v.(o))
        assert_equal 1, call_w.(o)
      end

      Process.warmup
      klasses.each_with_index { |k, i| k.class_eval { define_method(:v) { i * 10 } } if i.odd? }
      objs.each_with_index do |o, i|
        assert_equal(i.even? ? -i : i * 10, call_v.(o))
        assert_equal 3, o.w(1, k: 2)
      end
    RUBY
  end

  def test_caches_after_warmup_with_ractor
    assert_separately([], <<~'RUBY')
      $VERBOSE = nil
      class WarmupRactorCache; def foo = :old; def bar = :bar; end
      obj = WarmupRactorCache.new
      obj.foo
      obj.bar
      Process.warmup

      class WarmupRactorCache; def foo = :new; end
      assert_equal [:new, :bar], Ractor.new { o = WarmupRactorCache.new; [o.foo, o.bar] }.value
      assert_equal :new, obj.foo
      class WarmupRactorCache; def bar = :bar2; end
      assert_equal [:new, :bar2], Ractor.new { o = WarmupRactorCache.new; [o.foo, o.bar] }.value
    RUBY
  end
end

