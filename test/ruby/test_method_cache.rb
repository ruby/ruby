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

  def test_removed_methods_are_collected
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      captured = Class.new
      parent = Class.new
      child = Class.new(parent)
      mod = Module.new
      including = Class.new {include mod}

      # A class with a subclass, or a module, takes the path which only marks
      # the method as invalidated and leaves it in the method cache.
      [[parent, parent.new], [parent, child.new], [mod, including.new]].each do |owner, receiver|
        1000.times do |i|
          name = :"generated_#{owner.object_id}_#{receiver.object_id}_#{i}"
          value = captured.new
          owner.define_method(name) {value}
          receiver.__send__(name)
          owner.remove_method(name)
        end
      end

      GC.start
      assert_operator(ObjectSpace.each_object(captured).count, :<, 300)
    end;
  end

  def test_method_removed_during_argument_setup
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      collect = -> { GC.start; Array.new(10_000) { Object.new } }
      bound = Object.new
      [
        [Class.new { def foo = :iseq }, [], :iseq],
        [Class.new { define_method(:foo, Kernel.instance_method(:object_id)) }, [], :object_id],
        [Class.new { define_method(:foo, &bound.method(:itself)) }, [], bound],
        [Class.new { attr_reader :foo }, [], nil],
        [Class.new { attr_writer :bar; alias_method :foo, :bar= }, [1], 1],
        [Struct.new(:foo), [], nil],
        [Struct.new(:bar) { alias_method :foo, :bar= }, [1], 1],
      ].each do |klass, args, expected|
        receiver = klass.new
        expected = receiver.object_id if expected == :object_id
        kw = Object.new
        kw.define_singleton_method(:to_hash) do
          klass.remove_method(:foo)
          collect.()
          {}
        end
        assert_equal(expected, receiver.foo(*args, **kw))
      end

      Warning[:strict_unused_block] = true
      klass = Class.new { def foo(*args) = args }
      Warning.define_singleton_method(:warn) do |*|
        klass.remove_method(:foo)
        collect.()
      end
      assert_equal([1], klass.new.foo(1) {})

      klass = Struct.new(:foo)
      receiver = klass.new(1)
      trace = TracePoint.new(:c_call) do |tp|
        next unless tp.callee_id == :foo
        tp.disable
        klass.remove_method(:foo)
        collect.()
      end
      assert_equal(1, trace.enable { receiver.public_send(:foo) })

      klass = Class.new { attr_reader :foo }
      receiver = klass.new
      trace = TracePoint.new(:c_call) do |tp|
        next unless tp.callee_id == :foo
        tp.disable
        klass.remove_method(:foo)
        collect.()
      end
      assert_nil(trace.enable { receiver.foo })

      Warning[:deprecated] = true
      String.attr_writer(:foo)
      Warning.define_singleton_method(:warn) do |message, **|
        next unless message.include?("literal string")
        String.remove_method(:foo=)
        collect.()
      end
      events = []
      trace = TracePoint.new(:c_return) { |tp| events << tp.callee_id if tp.callee_id == :foo= }
      trace.enable { "chilled".foo = 1 }
      assert_equal([:foo=], events)

      klass = Class.new { attr_accessor :foo }
      receiver = klass.new
      TracePoint.new(:c_call) {}.enable { receiver.send(:foo=, 1) }
      assert_equal(1, receiver.foo)

      klass = Class.new { def foo(a: 1, **rest) = [a, rest.size] }
      key = Object.new
      key.define_singleton_method(:hash) { :a.hash }
      Symbol.prepend(Module.new do
        def ==(other) = super
        define_method(:eql?) do |other|
          if other.equal?(key)
            klass.remove_method(:foo)
            collect.()
          end
          super(other)
        end
      end)
      assert_equal([1, 1], klass.new.foo(**{key => 1}))
    end;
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

  def test_arity_check_after_calls_from_c_with_another_argc
    # A failure here can be a crash. -W0: the methods ignore their blocks.
    assert_separately(%w[-W0], <<~'RUBY')
      o = Object.new
      def o.required(a) = a
      def o.optional(a, b = 1) = [a, b]
      def o.two(a, b) = [a, b]

      [[:required, [], [0]], [:optional, [], [0]], [:two, [0], [0, 1]]].each do |mid, too_few, enough|
        call = ->(args) { o.public_send(mid, *args) }
        assert_raise(ArgumentError) { call.(too_few) }
        call.(enough)
        call_with_block = ->(args) { o.public_send(mid, *args) { } }
        call_with_block.(enough)
      end

      assert_raise(ArgumentError) { o.required { } }
      assert_raise(ArgumentError) { o.optional { } }
      assert_raise(ArgumentError) { o.two(0) { } }
    RUBY
  end
end
