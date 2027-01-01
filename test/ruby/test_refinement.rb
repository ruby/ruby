# frozen_string_literal: false
require 'test/unit'

class TestRefinement < Test::Unit::TestCase
  module Sandbox
    BINDING = binding
  end

  class Foo
    def x
      return "Foo#x"
    end

    def y
      return "Foo#y"
    end

    def a
      return "Foo#a"
    end

    def b
      return "Foo#b"
    end

    def call_x
      return x
    end
  end

  module FooExt
    refine Foo do
      def x
        return "FooExt#x"
      end

      def y
        return "FooExt#y " + super
      end

      def z
        return "FooExt#z"
      end

      def a
        return "FooExt#a"
      end

      private def b
        return "FooExt#b"
      end
    end
  end

  module FooExt2
    refine Foo do
      def x
        return "FooExt2#x"
      end

      def y
        return "FooExt2#y " + super
      end

      def z
        return "FooExt2#z"
      end
    end
  end

  class FooSub < Foo
    def x
      return "FooSub#x"
    end

    def y
      return "FooSub#y " + super
    end
  end

  class FooExtClient
    using TestRefinement::FooExt

    begin
      def self.map_x_on(foo)
        [foo].map(&:x)[0]
      end

      def self.invoke_x_on(foo)
        return foo.x
      end

      def self.invoke_y_on(foo)
        return foo.y
      end

      def self.invoke_z_on(foo)
        return foo.z
      end

      def self.send_z_on(foo)
        return foo.send(:z)
      end

      def self.send_b_on(foo)
        return foo.send(:b)
      end

      def self.public_send_z_on(foo)
        return foo.public_send(:z)
      end

      def self.public_send_b_on(foo)
        return foo.public_send(:b)
      end

      def self.method_z(foo)
        return foo.method(:z)
      end

      def self.instance_method_z(foo)
        return foo.class.instance_method(:z)
      end

      def self.invoke_call_x_on(foo)
        return foo.call_x
      end

      def self.return_proc(&block)
        block
      end
    end
  end

  class TestRefinement::FooExtClient2
    using TestRefinement::FooExt
    using TestRefinement::FooExt2

    begin
      def self.invoke_y_on(foo)
        return foo.y
      end

      def self.invoke_a_on(foo)
        return foo.a
      end
    end
  end

  def test_override
    foo = Foo.new
    assert_equal("Foo#x", foo.x)
    assert_equal("FooExt#x", FooExtClient.invoke_x_on(foo))
    assert_equal("Foo#x", foo.x)
  end

  def test_super
    foo = Foo.new
    assert_equal("Foo#y", foo.y)
    assert_equal("FooExt#y Foo#y", FooExtClient.invoke_y_on(foo))
    assert_equal("Foo#y", foo.y)
  end

  def test_super_not_chained
    foo = Foo.new
    assert_equal("Foo#y", foo.y)
    assert_equal("FooExt2#y Foo#y", FooExtClient2.invoke_y_on(foo))
    assert_equal("Foo#y", foo.y)
  end

  def test_using_same_class_refinements
    foo = Foo.new
    assert_equal("Foo#a", foo.a)
    assert_equal("FooExt#a", FooExtClient2.invoke_a_on(foo))
    assert_equal("Foo#a", foo.a)
  end

  def test_new_method
    foo = Foo.new
    assert_raise(NoMethodError) { foo.z }
    assert_equal("FooExt#z", FooExtClient.invoke_z_on(foo))
    assert_raise(NoMethodError) { foo.z }
  end

  module RespondTo
    class Super
      def foo
      end
    end

    class Sub < Super
    end

    module M
      refine Sub do
        def foo
        end
      end
    end
  end

  def test_send_should_use_refinements
    foo = Foo.new
    assert_raise(NoMethodError) { foo.send(:z) }
    assert_equal("FooExt#z", FooExtClient.send_z_on(foo))
    assert_equal("FooExt#b", FooExtClient.send_b_on(foo))
    assert_raise(NoMethodError) { foo.send(:z) }

    assert_equal(true, RespondTo::Sub.new.respond_to?(:foo))
  end

  def test_public_send_should_use_refinements
    foo = Foo.new
    assert_raise(NoMethodError) { foo.public_send(:z) }
    assert_equal("FooExt#z", FooExtClient.public_send_z_on(foo))
    assert_equal("Foo#b", foo.public_send(:b))
    assert_raise(NoMethodError) { FooExtClient.public_send_b_on(foo) }
  end

  module MethodIntegerPowEx
    refine Integer do
      def pow(*)
        :refine_pow
      end
    end
  end
  def test_method_should_use_refinements
    omit if Test::Unit::Runner.current_repeat_count > 0

    foo = Foo.new
    assert_raise(NameError) { foo.method(:z) }
    assert_equal("FooExt#z", FooExtClient.method_z(foo).call)
    assert_raise(NameError) { foo.method(:z) }
    assert_equal(8, eval(<<~EOS, Sandbox::BINDING))
      meth = 2.method(:pow)
      using MethodIntegerPowEx
      meth.call(3)
    EOS
    assert_equal(:refine_pow, eval_using(MethodIntegerPowEx, "2.pow(3)"))
    assert_equal(:refine_pow, eval_using(MethodIntegerPowEx, "2.method(:pow).(3)"))
  end

  module InstanceMethodIntegerPowEx
    refine Integer do
      def abs
        :refine_abs
      end
    end
  end
  def test_instance_method_should_use_refinements
    omit if Test::Unit::Runner.current_repeat_count > 0

    foo = Foo.new
    assert_raise(NameError) { Foo.instance_method(:z) }
    assert_equal("FooExt#z", FooExtClient.instance_method_z(foo).bind(foo).call)
    assert_raise(NameError) { Foo.instance_method(:z) }
    assert_equal(4, eval(<<~EOS, Sandbox::BINDING))
      meth = Integer.instance_method(:abs)
      using InstanceMethodIntegerPowEx
      meth.bind(-4).call
    EOS
    assert_equal(:refine_abs, eval_using(InstanceMethodIntegerPowEx, "Integer.instance_method(:abs).bind(-4).call"))
  end

  def test_no_local_rebinding
    foo = Foo.new
    assert_equal("Foo#x", foo.call_x)
    assert_equal("Foo#x", FooExtClient.invoke_call_x_on(foo))
    assert_equal("Foo#x", foo.call_x)
  end

  def test_subclass_is_prior
    sub = FooSub.new
    assert_equal("FooSub#x", sub.x)
    assert_equal("FooSub#x", FooExtClient.invoke_x_on(sub))
    assert_equal("FooSub#x", sub.x)
  end

  def test_super_in_subclass
    sub = FooSub.new
    assert_equal("FooSub#y Foo#y", sub.y)
    # not "FooSub#y FooExt#y Foo#y"
    assert_equal("FooSub#y Foo#y", FooExtClient.invoke_y_on(sub))
    assert_equal("FooSub#y Foo#y", sub.y)
  end

  def test_new_method_on_subclass
    sub = FooSub.new
    assert_raise(NoMethodError) { sub.z }
    assert_equal("FooExt#z", FooExtClient.invoke_z_on(sub))
    assert_raise(NoMethodError) { sub.z }
  end

  def test_module_eval
    foo = Foo.new
    assert_equal("Foo#x", foo.x)
    assert_equal("Foo#x", FooExt.module_eval { foo.x })
    assert_equal("Foo#x", FooExt.module_eval("foo.x"))
    assert_equal("Foo#x", foo.x)
  end

  def test_instance_eval_without_refinement
    foo = Foo.new
    ext_client = FooExtClient.new
    assert_equal("Foo#x", foo.x)
    assert_equal("Foo#x", ext_client.instance_eval { foo.x })
    assert_equal("Foo#x", foo.x)
  end

  module IntegerSlashExt
    refine Integer do
      def /(other) quo(other) end
    end
  end

  def test_override_builtin_method
    assert_equal(0, 1 / 2)
    assert_equal(Rational(1, 2), eval_using(IntegerSlashExt, "1 / 2"))
    assert_equal(0, 1 / 2)
  end

  module IntegerPlusExt
    refine Integer do
      def self.method_added(*args); end
      def +(other) "overridden" end
    end
  end

  def test_override_builtin_method_with_method_added
    assert_equal(3, 1 + 2)
    assert_equal("overridden", eval_using(IntegerPlusExt, "1 + 2"))
    assert_equal(3, 1 + 2)
  end

  def test_return_value_of_refine
    mod = nil
    result = nil
    Module.new {
      result = refine(Object) {
        mod = self
      }
    }
    assert_equal mod, result
  end

  module RefineSameClass
    REFINEMENT1 = refine(Integer) {
      def foo; return "foo" end
    }
    REFINEMENT2 = refine(Integer) {
      def bar; return "bar" end
    }
    REFINEMENT3 = refine(String) {
      def baz; return "baz" end
    }
  end

  def test_refine_same_class_twice
    assert_equal("foo", eval_using(RefineSameClass, "1.foo"))
    assert_equal("bar", eval_using(RefineSameClass, "1.bar"))
    assert_equal(RefineSameClass::REFINEMENT1, RefineSameClass::REFINEMENT2)
    assert_not_equal(RefineSameClass::REFINEMENT1, RefineSameClass::REFINEMENT3)
  end

  module IntegerFooExt
    refine Integer do
      def foo; "foo"; end
    end
  end

  def test_respond_to_should_use_refinements
    assert_equal(false, 1.respond_to?(:foo))
    assert_equal(true, eval_using(IntegerFooExt, "1.respond_to?(:foo)"))
  end

  module StringCmpExt
    refine String do
      def <=>(other) return 0 end
    end
  end

  module ArrayEachExt
    refine Array do
      def each
        super do |i|
          yield 2 * i
        end
      end
    end
  end

  def test_builtin_method_no_local_rebinding
    assert_equal(false, eval_using(StringCmpExt, '"1" >= "2"'))
    assert_equal(1, eval_using(ArrayEachExt, "[1, 2, 3].min"))
  end

  module RefinePrependedClass
    module M1
      def foo
        super << :m1
      end
    end

    class C
      prepend M1

      def foo
        [:c]
      end
    end

    module M2
      refine C do
        def foo
          super << :m2
        end
      end
    end
  end

  def test_refine_prepended_class
    x = eval_using(RefinePrependedClass::M2,
                   "TestRefinement::RefinePrependedClass::C.new.foo")
    assert_equal([:c, :m1, :m2], x)
  end

  module RefineModule
    module M
      def foo
        "M#foo"
      end

      def bar
        "M#bar"
      end

      def baz
        "M#baz"
      end
    end

    class C
      include M

      def baz
        "#{super} C#baz"
      end
    end

    module M2
      refine M do
        def foo
          "M@M2#foo"
        end

        def bar
          "#{super} M@M2#bar"
        end

        def baz
          "#{super} M@M2#baz"
        end
      end
    end

    using M2

    def self.call_foo
      C.new.foo
    end

    def self.call_bar
      C.new.bar
    end

    def self.call_baz
      C.new.baz
    end
  end

  def test_refine_module
    assert_equal("M@M2#foo", RefineModule.call_foo)
    assert_equal("M#bar M@M2#bar", RefineModule.call_bar)
    assert_equal("M#baz C#baz", RefineModule.call_baz)
  end

  def test_refine_neither_class_nor_module
    assert_raise(TypeError) do
      Module.new {
        refine Object.new do
        end
      }
    end
    assert_raise(TypeError) do
      Module.new {
        refine 123 do
        end
      }
    end
    assert_raise(TypeError) do
      Module.new {
        refine "foo" do
        end
      }
    end
  end

  def test_refine_in_class
    assert_raise(NoMethodError) do
      Class.new {
        refine Integer do
          def foo
            "c"
          end
        end
      }
    end
  end

  def test_main_using
    assert_in_out_err([], <<-INPUT, %w(:C :M), [])
      class C
        def foo
          :C
        end
      end

      module M
        refine C do
          def foo
            :M
          end
        end
      end

      c = C.new
      p c.foo
      using M
      p c.foo
    INPUT
  end

  def test_main_using_is_private
    assert_raise(NoMethodError) do
      eval("recv = self; recv.using Module.new", Sandbox::BINDING)
    end
  end

  def test_no_kernel_using
    assert_raise(NoMethodError) do
      using Module.new
    end
  end

  class UsingClass
  end

  def test_module_using_class
    assert_raise(TypeError) do
      eval("using TestRefinement::UsingClass", Sandbox::BINDING)
    end
  end

  def test_refine_without_block
    c1 = Class.new
    assert_raise_with_message(ArgumentError, "no block given") {
      Module.new do
        refine c1
      end
    }
  end

  module Inspect
    module M
      Integer = refine(Integer) {}
    end
  end

  def test_inspect
    assert_equal("#<refinement:Integer@TestRefinement::Inspect::M>",
                 Inspect::M::Integer.inspect)
  end

  def test_using_method_cache
    assert_in_out_err([], <<-INPUT, %w(:M1 :M2), [])
      class C
        def foo
          "original"
        end
      end

      module M1
        refine C do
          def foo
            :M1
          end
        end
      end

      module M2
        refine C do
          def foo
            :M2
          end
        end
      end

      c = C.new
      using M1
      p c.foo
      using M2
      p c.foo
    INPUT
  end

  module RedefineRefinedMethod
    class C
      def foo
        "original"
      end
    end

    module M
      refine C do
        def foo
          "refined"
        end
      end
    end

    class C
      EnvUtil.suppress_warning do
        def foo
          "redefined"
        end
      end
    end
  end

  def test_redefine_refined_method
    x = eval_using(RedefineRefinedMethod::M,
                   "TestRefinement::RedefineRefinedMethod::C.new.foo")
    assert_equal("refined", x)
  end

  module StringExt
    refine String do
      def foo
        "foo"
      end
    end
  end

  module RefineScoping
    refine String do
      def foo
        "foo"
      end

      def RefineScoping.call_in_refine_block
        "".foo
      end
    end

    def self.call_outside_refine_block
      "".foo
    end
  end

  def test_refine_scoping
    assert_equal("foo", RefineScoping.call_in_refine_block)
    assert_raise(NoMethodError) do
      RefineScoping.call_outside_refine_block
    end
  end

  module StringRecursiveLength
    refine String do
      def recursive_length
        if empty?
          0
        else
          self[1..-1].recursive_length + 1
        end
      end
    end
  end

  def test_refine_recursion
    x = eval_using(StringRecursiveLength, "'foo'.recursive_length")
    assert_equal(3, x)
  end

  module ToJSON
    refine Integer do
      def to_json; to_s; end
    end

    refine Array do
      def to_json; "[" + map { |i| i.to_json }.join(",") + "]" end
    end

    refine Hash do
      def to_json; "{" + map { |k, v| k.to_s.dump + ":" + v.to_json }.join(",") + "}" end
    end
  end

  def test_refine_mutual_recursion
    x = eval_using(ToJSON, "[{1=>2}, {3=>4}].to_json")
    assert_equal('[{"1":2},{"3":4}]', x)
  end

  def test_refine_with_proc
    assert_raise(ArgumentError) do
      Module.new {
        refine(String, &Proc.new {})
      }
    end
  end

  def test_using_in_module
    assert_raise(RuntimeError) do
      eval(<<-EOF, Sandbox::BINDING)
        $main = self
        module M
        end
        module M2
          $main.send(:using, M)
        end
      EOF
    end
  end

  def test_using_in_method
    assert_raise(RuntimeError) do
      eval(<<-EOF, Sandbox::BINDING)
        $main = self
        module M
        end
        class C
          def call_using_in_method
            $main.send(:using, M)
          end
        end
        C.new.call_using_in_method
      EOF
    end
  end

  def self.suppress_verbose
    verbose, $VERBOSE = $VERBOSE, nil
    yield
  ensure
    $VERBOSE = verbose
  end

  def test_include_into_refinement
    assert_raise(TypeError) do
      c = Class.new
      mixin = Module.new

      Module.new do
        refine c do
          include mixin
        end
      end
    end
  end

  def test_prepend_into_refinement
    assert_raise(TypeError) do
      c = Class.new
      mixin = Module.new

      Module.new do
        refine c do
          prepend mixin
        end
      end
    end
  end

  PrependAfterRefine_CODE = <<-EOC
  module PrependAfterRefine
    class C
      def foo
        "original"
      end
    end

    module M
      refine C do
        def foo
          "refined"
        end

        def bar
          "refined"
        end
      end
    end

    module Mixin
      def foo
        "mixin"
      end

      def bar
        "mixin"
      end
    end

    class C
      prepend Mixin
    end
  end
  EOC
  eval PrependAfterRefine_CODE

  def test_prepend_after_refine_wb_miss
    if /\A(arm|mips)/ =~ RUBY_PLATFORM
      omit "too slow cpu"
    end
    assert_normal_exit %Q{
      GC.stress = true
      10.times{
        #{PrependAfterRefine_CODE}
        Object.send(:remove_const, :PrependAfterRefine)
      }
    }, timeout: 60
  end

  def test_prepend_after_refine
    x = eval_using(PrependAfterRefine::M,
                   "TestRefinement::PrependAfterRefine::C.new.foo")
    assert_equal("refined", x)
    assert_equal("mixin", TestRefinement::PrependAfterRefine::C.new.foo)
    y = eval_using(PrependAfterRefine::M,
                   "TestRefinement::PrependAfterRefine::C.new.bar")
    assert_equal("refined", y)
    assert_equal("mixin", TestRefinement::PrependAfterRefine::C.new.bar)
  end

  module SuperInBlock
    class C
      def foo(*args)
        [:foo, *args]
      end
    end

    module R
      refine C do
        def foo(*args)
          tap do
            return super(:ref, *args)
          end
        end
      end
    end
  end

  def test_super_in_block
    bug7925 = '[ruby-core:52750] [Bug #7925]'
    x = eval_using(SuperInBlock::R,
                   "TestRefinement:: SuperInBlock::C.new.foo(#{bug7925.dump})")
    assert_equal([:foo, :ref, bug7925], x, bug7925)
  end

  module ModuleUsing
    using FooExt

    def self.invoke_x_on(foo)
      return foo.x
    end

    def self.invoke_y_on(foo)
      return foo.y
    end

    def self.invoke_z_on(foo)
      return foo.z
    end

    def self.send_z_on(foo)
      return foo.send(:z)
    end

    def self.public_send_z_on(foo)
      return foo.public_send(:z)
    end

    def self.method_z(foo)
      return foo.method(:z)
    end

    def self.invoke_call_x_on(foo)
      return foo.call_x
    end
  end

  def test_module_using
    foo = Foo.new
    assert_equal("Foo#x", foo.x)
    assert_equal("Foo#y", foo.y)
    assert_raise(NoMethodError) { foo.z }
    assert_equal("FooExt#x", ModuleUsing.invoke_x_on(foo))
    assert_equal("FooExt#y Foo#y", ModuleUsing.invoke_y_on(foo))
    assert_equal("FooExt#z", ModuleUsing.invoke_z_on(foo))
    assert_equal("Foo#x", foo.x)
    assert_equal("Foo#y", foo.y)
    assert_raise(NoMethodError) { foo.z }
  end

  def test_module_using_in_method
    assert_raise(RuntimeError) do
      Module.new.send(:using, FooExt)
    end
  end

  def test_module_using_invalid_self
    assert_raise(RuntimeError) do
      eval <<-EOF, Sandbox::BINDING
        module TestRefinement::TestModuleUsingInvalidSelf
          Module.new.send(:using, TestRefinement::FooExt)
        end
      EOF
    end
  end

  class Bar
  end

  module BarExt
    refine Bar do
      def x
        return "BarExt#x"
      end
    end
  end

  module FooBarExt
    include FooExt
    include BarExt
  end

  module FooBarExtClient
    using FooBarExt

    def self.invoke_x_on(foo)
      return foo.x
    end
  end

  def test_module_inclusion
    foo = Foo.new
    assert_equal("FooExt#x", FooBarExtClient.invoke_x_on(foo))
    bar = Bar.new
    assert_equal("BarExt#x", FooBarExtClient.invoke_x_on(bar))
  end

  module FooFoo2Ext
    include FooExt
    include FooExt2
  end

  module FooFoo2ExtClient
    using FooFoo2Ext

    def self.invoke_x_on(foo)
      return foo.x
    end

    def self.invoke_y_on(foo)
      return foo.y
    end
  end

  def test_module_inclusion2
    foo = Foo.new
    assert_equal("FooExt2#x", FooFoo2ExtClient.invoke_x_on(foo))
    assert_equal("FooExt2#y Foo#y", FooFoo2ExtClient.invoke_y_on(foo))
  end

  def test_eval_scoping
    assert_in_out_err([], <<-INPUT, ["HELLO WORLD", "dlrow olleh", "HELLO WORLD"], [])
      module M
        refine String do
          def upcase
            reverse
          end
        end
      end

      puts "hello world".upcase
      puts eval(%{using M; "hello world".upcase})
      puts "hello world".upcase
    INPUT
  end

  def test_eval_with_binding_scoping
    assert_in_out_err([], <<-INPUT, ["HELLO WORLD", "dlrow olleh", "dlrow olleh"], [])
      module M
        refine String do
          def upcase
            reverse
          end
        end
      end

      puts "hello world".upcase
      b = binding
      puts eval(%{using M; "hello world".upcase}, b)
      puts eval(%{"hello world".upcase}, b)
    INPUT
  end

  def test_case_dispatch_is_aware_of_refinements
    assert_in_out_err([], <<-RUBY, ["refinement used"], [])
      module RefineSymbol
        refine Symbol do
          def ===(other)
            true
          end
        end
      end

      using RefineSymbol

      case :a
      when :b
        puts "refinement used"
      else
        puts "refinement not used"
      end
    RUBY
  end

  def test_refined_module_instance_method
    assert_separately([], <<-"end;")
      module M
        def m = [:M]
      end
      module R
        refine M do
          def m = [:R, *super]
        end
      end
      using R
      m = M.instance_method(:m)
      assert_equal([:R, :M], m.bind_call(Object.new))
    end;
  end

  def test_bind_refined_module_method_to_class_not_including_module
    bug22614 = '[Bug #22614]'
    assert_separately([], <<-"end;")
      bug22614 = #{bug22614.dump}
      class C
        def m = [:C]
      end
      class D
        def m = [:D]
      end
      module M
      end
      class E < C
        include M
      end
      module R
        refine M do
          def m = [:R, *super]
        end
      end
      using R
      [E.instance_method(:m), M.instance_method(:m)].each do |um|
        assert_equal([:R, :D], um.bind_call(D.new), bug22614)
        assert_raise(NoMethodError, bug22614) {um.bind_call(Object.new)}
      end
      assert_equal([:R, :C], E.instance_method(:m).bind_call(E.new), bug22614)
    end;
  end

  def test_bind_module_method_with_unused_refinement
    bug22614 = '[Bug #22614]'
    assert_separately([], <<-"end;")
      bug22614 = #{bug22614.dump}
      class C
        def m = :C
      end
      class D
        def m = :D
      end
      module M
        def m = super
      end
      class E < C
        include M
      end
      module R
        refine M do
          def m = :R
        end
      end
      um = E.new.method(:m).unbind
      assert_equal(:D, um.bind_call(D.new), bug22614)
      assert_equal(:D, um.bind(D.new).call, bug22614)
    end;
  end

  def test_proc_refined_module_iclass_allocations_separate_classes
    assert_separately([], <<-"end;")
      module M
        def m = [:M]
      end
      module R1
        refine M do
          def m = [:R1, *super]
        end
      end
      module R2
        refine M do
          def m = [:R2, *super]
        end
      end
      GC.start
      starting_iclasses = ObjectSpace.count_objects[:T_ICLASS]
      100.times do
        c = Class.new { include M }
        o = c.new
        blk = ->(x) { x.m }
        refined_blks = Array.new(2) { |i| blk.refined(i.even? ? R1 : R2) }
        assert_equal([[:R1, :M], [:R2, :M]], refined_blks.map { it.call(o) })
        GC.start
        num_iclasses = ObjectSpace.count_objects[:T_ICLASS]
        2.times do |i|
          sym, mod = i.even? ? [:R1, R1] : [:R2, R2]
          refined_blk = blk.refined(mod)
          assert_equal([sym, :M], refined_blk.call(o))
          assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
          assert_equal([sym, :M], refined_blk.call(o))
          assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
        end
        GC.start
        assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
        assert_equal([[:R1, :M], [:R2, :M]], refined_blks.map { it.call(o) })
      end
      GC.start
      assert(ObjectSpace.count_objects[:T_ICLASS] - starting_iclasses < 100)
    end;
  end

  def test_proc_refined_module_iclass_allocations_separate_refinements
    assert_separately([], <<-"end;")
      module M
        def m = [:M]
      end
      class C
        include M
      end
      GC.start
      starting_iclasses = ObjectSpace.count_objects[:T_ICLASS]
      100.times do
        o = C.new
        r1 = Module.new do
          refine M do
            def m = [:R1, *super]
          end
        end
        r2 = Module.new do
          refine M do
            def m = [:R2, *super]
          end
        end
        blk = ->(x) { x.m }
        refined_blks = Array.new(2) { |i| blk.refined(i.even? ? r1 : r2) }
        assert_equal([[:R1, :M], [:R2, :M]], refined_blks.map { it.call(o) })
        GC.start
        num_iclasses = ObjectSpace.count_objects[:T_ICLASS]
        2.times do |i|
          sym, mod = i.even? ? [:R1, r1] : [:R2, r2]
          refined_blk = blk.refined(mod)
          assert_equal([sym, :M], refined_blk.call(o))
          assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
          assert_equal([sym, :M], refined_blk.call(o))
          assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
        end
        GC.start
        assert_operator(ObjectSpace.count_objects[:T_ICLASS], :<=, num_iclasses)
        assert_equal([[:R1, :M], [:R2, :M]], refined_blks.map { it.call(o) })
      end
      GC.start
      assert_operator(ObjectSpace.count_objects[:T_ICLASS] - starting_iclasses, :<, 100)
    end;
  end

  def test_super_in_refined_method_of_module_included_twice
    bug22616 = '[Bug #22616]'
    assert_separately([], <<-"end;")
      bug22616 = #{bug22616.dump}
      class C0
      end
      class C1 < C0
      end
      module M
      end
      C1.include M
      module R
        refine M do
          def m = [:R, *super]
          def n = super
        end
      end
      C0.include M
      assert_equal([C1, M, C0, M], C1.ancestors.take(4))
      class Object
        def m = [:Object]
      end
      using R
      2.times do
        assert_equal([:R, :R, :Object], C1.new.m, bug22616)
        assert_equal([:R, :Object], C0.new.m, bug22616)
        assert_raise(NoMethodError, bug22616) {C1.new.n}
        assert_raise(NoMethodError, bug22616) {C0.new.n}
      end
    end;
  end

  def test_super_in_refined_module_method
    assert_separately([], <<-"end;")
      class BasicObject
        def a
          raise 'defined?(super) true, should be false' if defined?(super)
          "B"
        end
      end

      module G
        def a
          raise 'defined?(super) false, should be true' unless defined?(super)
          "G" + super
        end
      end

      module F
        include G
        def a
          raise 'defined?(super) false, should be true' unless defined?(super)
          "F" + super
        end
      end

      class A
        def a
          raise 'defined?(super) false, should be true' unless defined?(super)
          "A" + super
        end
      end

      class B < A
        include F
      end

      module R
       refine F do
         def a
          raise 'defined?(super) false, should be true' unless defined?(super)
           "R"+super
         end
       end
      end
      using R

      expected = "RFGAB"
      o = B.new
      meth = o.method(:a)
      umeth = o.class.instance_method(:a)
      assert_equal(expected, o.a)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          assert(expected.end_with?(m.call))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          assert(expected.end_with?(sm.bind_call(o)))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(F, m.owner.target)
        m = super_method.(m)
        assert_equal(F, m.owner)
        m = super_method.(m)
        assert_equal(G, m.owner)
        m = super_method.(m)
        assert_equal(A, m.owner)
        m = super_method.(m)
        assert_equal(BasicObject, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_prepended_module_method
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      expected = [:R, :M, :C]
      o = C.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_send_and_sym_proc_to_super_in_refined_module_method
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      class C
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        include M
      end

      o = SC.new
      assert_equal([:R, :M, :C], o.send(:m))
      assert_equal([[:R, :M, :C]], [o].map(&:m))
    end;
  end

  def test_super_in_redefined_refined_module_method
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :M
        end
      end

      class C
        include M
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R1, *super]
          end
        end
      end
      using R

      expected = [:R1, :M]
      o = C.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      module R
        refine M do
          alias m m
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R2, *super]
          end
        end
      end

      expected = [:R2, :M]
      o = C.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_prepended_module_method_in_thread
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless Thread.new{defined?(super)}.value
          [:M, *Thread.new{super}.value]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless Thread.new{defined?(super)}.value
            Thread.new{[:R, *super]}.value
          end
        end
      end
      using R

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:R, :M, :SC, :R, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_method_uses_correct_iclass
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      module R1
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R1, *super]
          end
        end
      end

      module R2
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R2, *super]
          end
        end
      end

      module UR1R2
        using R1
        using R2
        def self.run = C.new.m
        def self.m = C.new.method(:m)
        def self.um = C.instance_method(:m)
      end

      module UR1
        using R1
        def self.run = C.new.m
        def self.m = C.new.method(:m)
        def self.um = C.instance_method(:m)
      end

      module UR2
        using R2
        def self.run = C.new.m
        def self.m = C.new.method(:m)
        def self.um = C.instance_method(:m)
      end

      assert_equal([:R2, :M, :C], UR1R2.run)
      assert_equal([:R1, :M, :C], UR1.run)
      assert_equal([:R2, :M, :C], UR2.run)

      super_method = ->(m) do
        sm = m.super_method
        assert_equal(m.unbind.super_method, sm.unbind) if m.is_a?(Method)
        sm
      end
      [UR1R2.m, UR1R2.um].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
      [UR1.m, UR1.um].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
      [UR2.m, UR2.um].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_prepended_module_method_called_by_other_method_same_object
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      module N
        include M
      end

      class C
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        include N
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      module N
        def n
          m
        end
      end

      expected = [:R, :M, :SC, :M, :C]
      o = SC.new
      meth = o.method(:n)
      umeth = o.class.instance_method(:n)
      assert_equal(expected, o.n)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [SC.new.method(:m), SC.instance_method(:m)].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_prepended_module_method_with_aliases
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:Mm, *super]
        end
        def n
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:Mn, *super]
        end
        def o
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:Mo, *super]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:Rm, *super]
          end
          def n
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:Rn, *super]
          end
          def o
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:Ro, *super]
          end
        end
      end
      using R

      module N
        include M
        def n = m
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        include N
        alias n m
        prepend M
      end

      class SSC < SC
        prepend M
        def n
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SSC, *super]
        end
      end

      class SSSC < SSC
        alias o n
        prepend M
      end

      class SSSSC < SSSC
        prepend M
        def o
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SSSSC, *super]
        end
      end

      expected = [:Ro, :Mo, :SSSSC, :Ro, :Mo, :Mn, :Mn, :SSC, :Rn, :Mn, :Mm, :Mm, :C]
      o = SSSSC.new
      meth = o.method(:o)
      umeth = o.class.instance_method(:o)
      assert_equal(expected, o.o)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SSSSC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SSSC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SSC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_prepended_module_method_called_by_other_object
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      o = Object.new
      def o.m = C.new.m
      assert_equal([:R, :M, :C], o.m)
    end;
  end

  def test_super_in_refined_prepended_module_method_refined_multiple_times
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      module R1
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R1, *super]
          end
        end
      end
      using R1

      module R2
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R2, *super]
          end
        end
      end
      using R2

      expected = [:R2, :R1, :M, :C]
      o = C.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_method_prepended_multiple_times
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          [:C]
        end
      end

      class SC < C
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:R, :M, :SC, :R, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end

      while meth = meth.super_method
        expected.shift
        assert_equal(expected, meth.call)
      end
    end;
  end

  def test_super_in_refined_module_method_with_multiple_refined_modules
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      module N
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:N, *super]
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:RM, *super]
          end
        end

        refine N do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:RN, *super]
          end
        end
      end
      using R

      class C
        prepend M
        prepend N
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        prepend N
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:RM, :M, :N, :SC, :RN, :N, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner.target)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_method_with_super_method_after_refinement
    assert_separately([], <<-"end;")
      module M
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:R, *super]
          end
        end
      end
      using R

      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:R, :M, :SC, :R, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_method_with_multiple_refined_modules_with_super_method_after_refinement
    assert_separately([], <<-"end;")
      module M
      end

      module N
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:RM, *super]
          end
        end

        refine N do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            [:RN, *super]
          end
        end
      end
      using R

      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:M, *super]
        end
      end

      module N
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:N, *super]
        end
      end

      class C
        prepend M
        prepend N
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        prepend N
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:RM, :M, :RN, :N, :SC, :RN, :N, :RM, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner.target)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner.target)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_method_in_nested_block
    assert_separately([], <<-"end;")
      module M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:M, *super]}.flatten}.call
        end
      end

      module R
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R, *super]}.flatten}.call
          end
        end
      end
      using R

      class C
        prepend M
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          [:SC, *super]
        end
      end

      expected = [:R, :M, :SC, :R, :M, :C]
      o = SC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, o.m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_instance_exec_in_refined_module_method
    assert_separately([], <<-"end;")
      module M
        def last = :M
      end

      module R
        refine M do
          def first(new_self) = new_self.instance_exec { super() }
          def last(new_self) = new_self.instance_exec { super() }
          def frozen?(new_self) = new_self.instance_exec { super() }
        end
      end
      using R

      class Sub < Array
        include M
      end

      class Other
        include M
      end

      class Prepended < Array
        prepend M

        def first = [:prepended, super]
      end

      # `super` continues onto the ancestors of the class with the refined
      # module. `self` needs to be an instance of the class when it lands in
      # a method from a class, but not when it lands in one from a module.
      [0x6f56, Other.new].each do |new_self|
        assert_raise_with_message(TypeError, /\#{new_self.class} \\(expected Array\\)/) do
          Sub.new.first(new_self)
        end
        assert_equal(:M, Sub.new.last(new_self))
      end

      # The next class is the one the module is prepended to
      [0x6f56, [], Sub.new].each do |new_self|
        assert_raise_with_message(TypeError, /\#{new_self.class} \\(expected Prepended\\)/) do
          Prepended.new.first(new_self)
        end
      end

      # Control: `self` is an instance of the next class
      assert_equal(:array, Sub.new.first([:array]))
      assert_equal(:M, Sub.new.last([:array]))
      assert_equal([:prepended, :array], Prepended.new.first(Prepended.new.push(:array)))
      assert_equal(true, Other.new.frozen?([].freeze))
    end;
  end

  def test_super_in_instance_exec_through_visibility_change_in_refinement
    assert_separately([], <<-"end;")
      module Forwarder; end
      module PlainForwarder; private :hash; end

      module R
        # At one point, as an implementation detail, this forwarded to the next
        # method using rb_call_super() (public C API), unlike PlainForwarder.
        refine(Forwarder) { private :hash }
      end

      using R

      module M
        def hash(new_self) = new_self.instance_exec { super() }
      end

      class Sub < Array
        include Forwarder
        include M
      end

      class SubWithBoth < Array
        include PlainForwarder
        include Forwarder
        include M
      end

      [Sub, SubWithBoth].each do |klass|
        assert_raise_with_message(TypeError, /Integer \\(expected Array\\)/) do
          klass.new.hash(1)
        end

        # Control: fine to `super` into Array#hash with an Array
        assert_equal([:vanilla].hash, klass.new.hash([:vanilla]))
      end
    end;
  end

  def test_super_in_instance_exec_landing_in_refined_class_method
    assert_separately([], <<-"end;")
      class Refined < Array; end
      class Unused < Array; end

      module R
        refine(Refined) { def first = [:refined, super] }
      end

      module Inactive
        refine(Unused) { def first = :unused }
      end

      using R

      module M
        def first(new_self) = new_self.instance_exec { super() }
      end

      class Sub < Refined
        include M
      end

      class SubOfUnused < Unused
        include M
      end

      # Has the module, but is not an array
      Integer.include(M)

      # As with UnboundMethod#bind, a method from a refinement of a class is
      # for instances of the class.
      # Repeat since the call site caches the method from the refinement.
      3.times do
        assert_raise_with_message(TypeError, /Integer \\(expected Refined\\)/) do
          Sub.new.first(0x6f56)
        end
      end

      # Control: `self` is an instance of the refined class
      assert_equal([:refined, :sub], Sub.new.first(Sub.new.push(:sub)))

      # Without the refinement activated, `super` goes past the refined class
      # and lands in a method that `self` can run.
      2.times { assert_equal(:array, SubOfUnused.new.first([:array])) }
    end;
  end

  def test_super_in_instance_exec_in_refined_class_method
    assert_separately([], <<-"end;")
      class Sub < Array; end

      module R
        refine Sub do
          def first(new_self) = new_self.instance_exec { super() }
        end
      end
      using R

      assert_raise_with_message(TypeError, /Object \\(expected Array\\)/) do
        Sub.new.first(Object.new)
      end

      # Not an instance of the refined class, but `super` lands in Array#first
      assert_equal(:array, Sub.new.first([:array]))

      assert_equal(:sub, Sub.new.first(Class.new(Sub).new.push(:sub)))
    end;
  end

  def test_super_in_instance_exec_in_bound_refined_class_method
    assert_separately([], <<-"end;")
      class Sub < Array
        def first = :sub_first
      end

      module R
        refine Array do
          def first(new_self) = new_self.instance_exec { super() }
        end

        refine Numeric do
          def nan?(new_self) = new_self.instance_exec { super() }
        end
      end

      # Binding a method of the refinement itself makes `super` start
      # from the class of the bound object, not from the refined class.
      refined_first = R.refinements.find { _1.target == Array }.instance_method(:first)
      refined_nan = R.refinements.find { _1.target == Numeric }.instance_method(:nan?)

      # An integer is an instance of the refined class,
      # but `super` lands in Float#nan?
      assert_raise_with_message(TypeError, /Integer \\(expected Float\\)/) do
        refined_nan.bind_call(1.5, 0x6f56)
      end

      assert_equal(true, refined_nan.bind_call(1.5, Float::NAN))

      # Array is the refined class, but it is not type-safe to
      # run a Sub method on an Array instance.
      assert_raise_with_message(TypeError, /Array \\(expected Sub\\)/) do
        refined_first.bind_call(Sub.new, [])
      end

      assert_equal(:sub_first, refined_first.bind_call(Sub.new, Sub.new))

      assert_equal(:elem, refined_first.bind_call([], Sub.new.push(:elem)))
    end;
  end

  def test_super_in_refined_module_method_combined_cases
    assert_separately([], <<-"end;")
      module M
        define_method(:m) do
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:M, *super()]}.flatten}.call
        end
      end

      module N
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:N, *super]}.flatten}.call
        end
      end

      module P
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:P, *super]}.flatten}.call
        end
      end

      module R1
        refine M do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R1M, *super]}.flatten}.call
          end
        end

        refine N do
          define_method(:m) do
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R1N, *super()]}.flatten}.call
          end
        end

        refine P do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R1P, *super]}.flatten}.call
          end
        end
      end
      using R1

      module R2
        refine M do
          define_method(:m) do
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R2M, *super()]}.flatten}.call
          end
        end

        refine N do
          def m
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R2N, *super]}.flatten}.call
          end
        end

        refine P do
          define_method(:m) do
            raise 'defined?(super) false, should be true' unless defined?(super)
            ->{Array.new(1){[:R2P, *super()]}.flatten}.call
          end
        end
      end
      using R2

      class C
        prepend M
        prepend N
        def m
          raise 'defined?(super) true, should be false' if defined?(super)
          :C
        end
      end

      class SC < C
        include P
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:SC, *super]}.flatten}.call
        end
      end

      class SSC < SC
        prepend N
        prepend M
        def m
          raise 'defined?(super) false, should be true' unless defined?(super)
          ->{Array.new(1){[:SSC, *super]}.flatten}.call
        end
      end

      o = Object.new
      def o.m = SSC.new.m
      expected = [:R2M, :R1M, :M, :N, :SSC, :SC, :R2P, :R1P, :P, :N, :M, :C]
      assert_equal(expected, o.m)
      o = SSC.new
      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_equal(expected, meth.call)
      assert_equal(expected, umeth.bind_call(o))

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
          v = m.call
          assert_equal(expected[-v.size...], Array(v))
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
          v = m.bind_call(o)
          assert_equal(expected[-v.size...], Array(v))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(SSC, m.owner)
        m = super_method.(m)
        assert_equal(SC, m.owner)
        m = super_method.(m)
        assert_equal(P, m.owner.target)
        m = super_method.(m)
        assert_equal(P, m.owner.target)
        m = super_method.(m)
        assert_equal(P, m.owner)
        m = super_method.(m)
        assert_equal(N, m.owner)
        m = super_method.(m)
        assert_equal(M, m.owner)
        m = super_method.(m)
        assert_equal(C, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_super_in_refined_module_bmethod_with_no_super_method
    assert_separately([], <<-"end;")
      called = []
      M = Module.new do
        define_method(:m) do
          called << :M
          raise 'defined?(super) true, should be false' if defined?(super)
          super()
        end
      end

      class C
        prepend M
      end

      R = Module.new do
        refine M do
          define_method(:m) do
            called << :R
            raise 'defined?(super) false, should be true' unless defined?(super)
            super()
          end
        end
      end
      using R

      o = C.new
      assert_raise(NoMethodError) { o.m }
      assert_equal([:R, :M], called)

      meth = o.method(:m)
      umeth = o.class.instance_method(:m)
      assert_raise(NoMethodError) { meth.call }
      assert_raise(NoMethodError) { umeth.bind_call(o) }

      super_method = ->(m) do
        sm = m.super_method
        if m.is_a?(Method)
          assert_equal(m.unbind.super_method, sm.unbind)
        else
          assert_equal(m.bind(o).super_method, sm.bind(o))
        end
        sm
      end
      [meth, umeth].each do |m|
        assert_equal(M, m.owner.target)
        m = super_method.(m)
        assert_equal(M, m.owner)
        assert_nil(m.super_method)
      end
    end;
  end

  def test_refine_after_using
    assert_separately([], <<-"end;")
      bug8880 = '[ruby-core:57079] [Bug #8880]'
      module Test
        refine(String) do
        end
      end
      using Test
      def t
        'Refinements are broken!'.dup.chop!
      end
      t
      module Test
        refine(String) do
          def chop!
            self.sub!(/broken/, 'fine')
          end
        end
      end
      assert_equal('Refinements are fine!', t, bug8880)
    end;
  end

  {
    zsuper: "public :a",
    super: "def a = super"
  }.each do |desc, method_def|
    define_method :"test_modify_#{desc}_refinement_method_in_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
          alias a a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        class A
          def a = :b
        end
        assert_equal(:b, B.new.a)
      end;
    end

    define_method :"test_modify_#{desc}_refinement_method_in_module_prepended_to_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :a
          alias a a
        end

        class A
          prepend M
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
        end
        assert_equal(:b, B.new.a)
      end;
    end

    define_method :"test_modify_#{desc}_refinement_method_in_module_included_in_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :a
          alias a a
        end

        class A
          include M
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
        end
        assert_equal(:b, B.new.a)
      end;
    end

    define_method :"test_remove_#{desc}_refinement_method_from_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
          private def a = :b
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, C.new.a)

        class B
          remove_method(:a)
        end
        assert_equal(:a, C.new.a)
      end;
    end

    define_method :"test_remove_#{desc}_refinement_method_from_module_prepended_to_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          prepend M
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, B.new.a)

        module M
          remove_method(:a)
        end
        assert_equal(:a, B.new.a)
      end;
    end

    define_method :"test_remove_#{desc}_refinement_method_from_module_prepended_to_class" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          prepend M
          private def a = :a
        end

        module R
          refine A do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, A.new.a)

        module M
          remove_method(:a)
        end
        assert_equal(:a, A.new.a)
      end;
    end

    define_method :"test_remove_#{desc}_refinement_method_from_module_included_in_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          private def a = :a
        end

        class B < A
          include M
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, C.new.a)

        module M
          remove_method(:a)
        end
        assert_equal(:a, C.new.a)
      end;
    end

    define_method :"test_remove_#{desc}_refinement_method_from_module_included_in_class" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          private def a = :a
        end

        class B < A
          include M
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, B.new.a)

        module M
          remove_method(:a)
        end
        assert_equal(:a, B.new.a)
      end;
    end

    define_method :"test_undef_#{desc}_refinement_method_in_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
          private def a = :b
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, C.new.a)

        class B
          undef_method(:a)
        end
        assert_raise(NoMethodError) { C.new.a }
      end;
    end

    define_method :"test_undef_#{desc}_refinement_method_in_module_prepended_to_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          prepend M
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, B.new.a)

        module M
          undef_method(:a)
        end
        assert_raise(NoMethodError) { B.new.a }
      end;
    end

    define_method :"test_undef_#{desc}_refinement_method_in_module_prepended_to_class" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          prepend M
          private def a = :a
        end

        module R
          refine A do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, A.new.a)

        module M
          undef_method(:a)
        end
        assert_raise(NoMethodError) { A.new.a }
      end;
    end

    define_method :"test_undef_#{desc}_refinement_method_in_module_included_in_superclass" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          private def a = :a
        end

        class B < A
          include M
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, C.new.a)

        module M
          undef_method(:a)
        end
        assert_raise(NoMethodError) { C.new.a }
      end;
    end

    define_method :"test_undef_#{desc}_refinement_method_in_module_included_in_class" do
      assert_separately([], <<-"end;")
        module M
          private def a = :b
        end

        class A
          private def a = :a
        end

        class B < A
          include M
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:b, B.new.a)

        module M
          undef_method(:a)
        end
        assert_raise(NoMethodError) { B.new.a }
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_prepending_to_class" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        module R
          refine A do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, A.new.a)

        module M
          def a = :b
        end
        A.prepend M
        assert_equal(:b, A.new.a)
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_prepending_to_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
        end
        A.prepend M
        assert_equal(:b, B.new.a)
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_including_in_class" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
        end
        B.include M
        assert_equal(:b, B.new.a)
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_including_in_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, C.new.a)

        module M
          def a = :b
        end
        B.include M
        assert_equal(:b, C.new.a)
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_prepending_undef_to_class" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        module R
          refine A do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, A.new.a)

        module M
          def a = :b
          undef_method :a
        end
        A.prepend M
        assert_raise(NoMethodError) { A.new.a }
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_prepending_undef_to_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
          undef_method :a
        end
        A.prepend M
        assert_raise(NoMethodError) { B.new.a }
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_including_undef_in_class" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        module R
          refine B do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, B.new.a)

        module M
          def a = :b
          undef_method :a
        end
        B.include M
        assert_raise(NoMethodError) { B.new.a }
      end;
    end

    define_method :"test_override_#{desc}_refinement_method_by_including_undef_in_superclass" do
      assert_separately([], <<-"end;")
        class A
          private def a = :a
        end

        class B < A
        end

        class C < B
        end

        module R
          refine C do
            #{method_def}
          end
        end
        using R
        assert_equal(:a, C.new.a)

        module M
          def a = :b
          undef_method :a
        end
        B.include M
        assert_raise(NoMethodError) { C.new.a }
      end;
    end
  end

  def test_zsuper_refinement_method_arity_and_parameters
    assert_separately([], <<-"end;")
      class A
        private def a(b) = b
      end

      class B < A
        public :a
      end

      module R
        refine A do
          public :a
        end
      end
      using R

      m = B.instance_method(:a)
      assert_equal(1, m.arity)
      assert_equal([[:req, :b]], m.parameters)

      m = A.instance_method(:a)
      assert_equal(1, m.arity)
      assert_equal([[:req, :b]], m.parameters)
    end;
  end

  def test_instance_methods
    bug8881 = '[ruby-core:57080] [Bug #8881]'
    assert_not_include(Foo.instance_methods(false), :z, bug8881)
    assert_not_include(FooSub.instance_methods(true), :z, bug8881)
  end

  def test_method_defined
    assert_not_send([Foo, :method_defined?, :z])
    assert_not_send([FooSub, :method_defined?, :z])
  end

  def test_undef_refined_method
    bug8966 = '[ruby-core:57466] [Bug #8966]'

    assert_in_out_err([], <<-INPUT, ["NameError"], [], bug8966)
      module Foo
        refine Object do
          def foo
            puts "foo"
          end
        end
      end

      using Foo

      class Object
        begin
          undef foo
        rescue Exception => e
          p e.class
        end
      end
    INPUT

    assert_in_out_err([], <<-INPUT, ["NameError"], [], bug8966)
      module Foo
        refine Object do
          def foo
            puts "foo"
          end
        end
      end

      # without `using Foo'

      class Object
        begin
          undef foo
        rescue Exception => e
          p e.class
        end
      end
    INPUT
  end

  def test_refine_undefed_method_and_call
    assert_in_out_err([], <<-INPUT, ["NoMethodError"], [])
      class Foo
        def foo
        end

        undef foo
      end

      module FooExt
        refine Foo do
          def foo
          end
        end
      end

      begin
        Foo.new.foo
      rescue => e
        p e.class
      end
    INPUT
  end

  def test_refine_undefed_method_and_send
    assert_in_out_err([], <<-INPUT, ["NoMethodError"], [])
      class Foo
        def foo
        end

        undef foo
      end

      module FooExt
        refine Foo do
          def foo
          end
        end
      end

      begin
        Foo.new.send(:foo)
      rescue => e
        p e.class
      end
    INPUT
  end

  def test_adding_private_method
    bug9452 = '[ruby-core:60111] [Bug #9452]'

    assert_in_out_err([], <<-INPUT, ["Success!", "NoMethodError"], [], bug9452)
      module R
        refine Object do
          def m
            puts "Success!"
          end

          private(:m)
        end
      end

      using R

      m
      42.m rescue p($!.class)
    INPUT
  end

  def test_making_private_method_public
    bug9452 = '[ruby-core:60111] [Bug #9452]'

    assert_in_out_err([], <<-INPUT, ["Success!", "Success!"], [], bug9452)
        class Object
          private
          def m
          end
        end

        module R
          refine Object do
            def m
              puts "Success!"
            end
          end
        end

        using R
        m
        42.m
    INPUT
  end

  def test_refined_protected_methods
    assert_separately([], <<-"end;")
    bug18806 = '[ruby-core:108705] [Bug #18806]'
    class C; end

    module R
      refine C do
        def refined_call_foo = foo
        def refined_call_foo_on(other) = other.foo

        protected

        def foo = :foo
      end
    end

    class C
      using R

      def call_foo = foo
      def call_foo_on(other) = other.foo
    end

    c = C.new
    assert_equal :foo, c.call_foo, bug18806
    assert_equal :foo, c.call_foo_on(c), bug18806
    assert_equal :foo, c.call_foo_on(C.new), bug18806

    using R
    assert_equal :foo, c.refined_call_foo, bug18806
    assert_equal :foo, c.refined_call_foo_on(c), bug18806
    assert_equal :foo, c.refined_call_foo_on(C.new), bug18806
    end;
  end

  def test_refine_basic_object
    assert_separately([], <<-"end;")
    bug10106 = '[ruby-core:64166] [Bug #10106]'
    module RefinementBug
      refine BasicObject do
        def foo
          1
        end
      end
    end

    assert_raise(NoMethodError, bug10106) {Object.new.foo}
    end;

    assert_separately([], <<-"end;")
    bug10707 = '[ruby-core:67389] [Bug #10707]'
    module RefinementBug
      refine BasicObject do
        def foo
        end
      end
    end

    assert(methods, bug10707)
    assert_raise(NameError, bug10707) {method(:foo)}
    end;
  end

  def test_change_refined_new_method_visibility
    assert_separately([], <<-"end;")
    bug10706 = '[ruby-core:67387] [Bug #10706]'
    module RefinementBug
      refine Object do
        def foo
        end
      end
    end

    assert_raise(NameError, bug10706) {private(:foo)}
    end;
  end

  def test_alias_refined_method
    assert_separately([], <<-"end;")
    bug10731 = '[ruby-core:67523] [Bug #10731]'

    class C
    end

    module RefinementBug
      refine C do
        def foo
        end

        def bar
        end
      end
    end

    assert_raise(NameError, bug10731) do
      class C
        alias foo bar
      end
    end
    end;
  end

  def test_singleton_method_should_not_use_refinements
    assert_separately([], <<-"end;")
    bug10744 = '[ruby-core:67603] [Bug #10744]'

    class C
    end

    module RefinementBug
      refine C.singleton_class do
        def foo
        end
      end
    end

    assert_raise(NameError, bug10744) { C.singleton_method(:foo) }
    end;
  end

  def test_refined_method_defined
    assert_separately([], <<-"end;")
    bug10753 = '[ruby-core:67656] [Bug #10753]'

    c = Class.new do
      def refined_public; end
      def refined_protected; end
      def refined_private; end

      public :refined_public
      protected :refined_protected
      private :refined_private
    end

    m = Module.new do
      refine(c) do
        def refined_public; end
        def refined_protected; end
        def refined_private; end

        public :refined_public
        protected :refined_protected
        private :refined_private
      end
    end

    using m

    assert_equal(true, c.public_method_defined?(:refined_public), bug10753)
    assert_equal(false, c.public_method_defined?(:refined_protected), bug10753)
    assert_equal(false, c.public_method_defined?(:refined_private), bug10753)

    assert_equal(false, c.protected_method_defined?(:refined_public), bug10753)
    assert_equal(true, c.protected_method_defined?(:refined_protected), bug10753)
    assert_equal(false, c.protected_method_defined?(:refined_private), bug10753)

    assert_equal(false, c.private_method_defined?(:refined_public), bug10753)
    assert_equal(false, c.private_method_defined?(:refined_protected), bug10753)
    assert_equal(true, c.private_method_defined?(:refined_private), bug10753)
    end;
  end

  def test_undefined_refined_method_defined
    assert_separately([], <<-"end;")
    bug10753 = '[ruby-core:67656] [Bug #10753]'

    c = Class.new

    m = Module.new do
      refine(c) do
        def undefined_refined_public; end
        def undefined_refined_protected; end
        def undefined_refined_private; end
        public :undefined_refined_public
        protected :undefined_refined_protected
        private :undefined_refined_private
      end
    end

    using m

    assert_equal(false, c.public_method_defined?(:undefined_refined_public), bug10753)
    assert_equal(false, c.public_method_defined?(:undefined_refined_protected), bug10753)
    assert_equal(false, c.public_method_defined?(:undefined_refined_private), bug10753)

    assert_equal(false, c.protected_method_defined?(:undefined_refined_public), bug10753)
    assert_equal(false, c.protected_method_defined?(:undefined_refined_protected), bug10753)
    assert_equal(false, c.protected_method_defined?(:undefined_refined_private), bug10753)

    assert_equal(false, c.private_method_defined?(:undefined_refined_public), bug10753)
    assert_equal(false, c.private_method_defined?(:undefined_refined_protected), bug10753)
    assert_equal(false, c.private_method_defined?(:undefined_refined_private), bug10753)
    end;
  end

  def test_remove_refined_method
    assert_separately([], <<-"end;")
    bug10765 = '[ruby-core:67722] [Bug #10765]'

    class C
      def foo
        "C#foo"
      end
    end

    module RefinementBug
      refine C do
        def foo
          "RefinementBug#foo"
        end
      end
    end

    using RefinementBug

    class C
      remove_method :foo
    end

    assert_equal("RefinementBug#foo", C.new.foo, bug10765)
    end;
  end

  def test_remove_undefined_refined_method
    assert_separately([], <<-"end;")
    bug10765 = '[ruby-core:67722] [Bug #10765]'

    class C
    end

    module RefinementBug
      refine C do
        def foo
        end
      end
    end

    using RefinementBug

    assert_raise(NameError, bug10765) {
      class C
        remove_method :foo
      end
    }
    end;
  end

  module NotIncludeSuperclassMethod
    class X
      def foo
      end
    end

    class Y < X
    end

    module Bar
      refine Y do
        def foo
        end
      end
    end
  end

  def test_instance_methods_not_include_superclass_method
    bug10826 = '[ruby-dev:48854] [Bug #10826]'
    assert_not_include(NotIncludeSuperclassMethod::Y.instance_methods(false),
                       :foo, bug10826)
    assert_include(NotIncludeSuperclassMethod::Y.instance_methods(true),
                   :foo, bug10826)
  end

  def test_undef_original_method
    assert_in_out_err([], <<-INPUT, ["NoMethodError"], [])
      module NoPlus
        refine String do
          undef +
        end
      end

      using NoPlus
      "a" + "b" rescue p($!.class)
    INPUT
  end

  def test_undef_prepended_method
    bug13096 = '[ruby-core:78944] [Bug #13096]'
    klass = EnvUtil.labeled_class("X") do
      def foo; end
    end
    klass.prepend(Module.new)
    ext = EnvUtil.labeled_module("Ext") do
      refine klass do
        def foo
        end
      end
    end
    assert_nothing_raised(NameError, bug13096) do
      klass.class_eval do
        undef :foo
      end
    end
    ext
  end

  def test_call_refined_method_in_duplicate_module
    bug10885 = '[ruby-dev:48878]'
    assert_in_out_err([], <<-INPUT, [], [], bug10885)
      module M
        refine Object do
          def raise
            # do nothing
          end
        end

        class << self
          using M
          def m0
            raise
          end
        end

        using M
        def M.m1
          raise
        end
      end

      M.dup.m0
      M.dup.m1
    INPUT
  end

  def test_check_funcall_undefined
    bug11117 = '[ruby-core:69064] [Bug #11117]'

    x = Class.new
    Module.new do
      refine x do
        def to_regexp
          //
        end
      end
    end

    assert_nothing_raised(NoMethodError, bug11117) {
      assert_nil(Regexp.try_convert(x.new))
    }
  end

  def test_funcall_inherited
    bug11117 = '[ruby-core:69064] [Bug #11117]'

    Module.new {refine(Dir) {def to_s; end}}
    x = Class.new(Dir).allocate
    assert_nothing_raised(NoMethodError, bug11117) {
      x.inspect
    }
  end

  def test_alias_refined_method2
    bug11182 = '[ruby-core:69360]'
    assert_in_out_err([], <<-INPUT, ["C"], [], bug11182)
      class C
        def foo
          puts "C"
        end
      end

      module M
        refine C do
          def foo
            puts "Refined C"
          end
        end
      end

      class D < C
        alias bar foo
      end

      using M
      D.new.bar
    INPUT
  end

  def test_reopen_refinement_module
    assert_separately([], <<-"end;")
      class C
      end

      module R
        refine C do
          def m
            :foo
          end
        end
      end

      using R
      def m
        C.new.m
      end

      assert_equal(:foo, C.new.m)
      assert_equal(:foo, m)

      module R
        refine C do

          assert_equal(:foo, C.new.m)
          assert_equal(:foo, m)

          alias m m

          assert_equal(:foo, C.new.m)
          assert_equal(:foo, m)

          def m
            :bar
          end

          assert_equal(:bar, C.new.m, "[ruby-core:71423] [Bug #11672]")
          assert_equal(:bar, m, "[Bug #20285]")
        end
      end

      assert_equal(:bar, C.new.m, "[ruby-core:71423] [Bug #11672]")
      assert_equal(:bar, m, "[Bug #20285]")
    end;
  end

  module MixedUsing1
    class C
      def foo
        :orig_foo
      end
    end

    module R1
      refine C do
        def foo
          [:R1, super]
        end
      end
    end

    module_function

    def foo
      [:foo, C.new.foo]
    end

    using R1

    def bar
      [:bar, C.new.foo]
    end
  end

  module MixedUsing2
    class C
      def foo
        :orig_foo
      end
    end

    module R1
      refine C do
        def foo
          [:R1_foo, super]
        end
      end
    end

    module R2
      refine C do
        def bar
          [:R2_bar, C.new.foo]
        end

        using R1

        def baz
          [:R2_baz, C.new.foo]
        end
      end
    end

    using R2
    module_function
    def f1; C.new.bar; end
    def f2; C.new.baz; end
  end

  def test_mixed_using
    assert_equal([:foo, :orig_foo], MixedUsing1.foo)
    assert_equal([:bar, [:R1, :orig_foo]], MixedUsing1.bar)

    assert_equal([:R2_bar, :orig_foo], MixedUsing2.f1)
    assert_equal([:R2_baz, [:R1_foo, :orig_foo]], MixedUsing2.f2)
  end

  module MethodMissing
    class Foo
    end

    module Bar
      refine Foo  do
        def method_missing(mid, *args)
          "method_missing refined"
        end
      end
    end

    using Bar

    def self.call_undefined_method
      Foo.new.foo
    end
  end

  def test_method_missing
    assert_raise(NoMethodError) do
      MethodMissing.call_undefined_method
    end
  end

  module VisibleRefinements
    module RefA
      refine Object do
        def in_ref_a
        end

        RefA.const_set(:REF, self)
      end
    end

    module RefB
      refine Object do
        def in_ref_b
        end

        RefB.const_set(:REF, self)
      end
    end

    module RefC
      using RefA

      refine Object do
        def in_ref_c
        end

        RefC.const_set(:REF, self)
      end
    end

    module Foo
      using RefB
      USED_MODS = Module.used_modules
      USED_REFS = Module.used_refinements
    end

    module Bar
      using RefC
      USED_MODS = Module.used_modules
      USED_REFS = Module.used_refinements
    end

    module Combined
      using RefA
      using RefB
      USED_MODS = Module.used_modules
      USED_REFS = Module.used_refinements
    end
  end

  def test_used_modules
    ref = VisibleRefinements
    assert_equal [], Module.used_modules
    assert_equal [ref::RefB], ref::Foo::USED_MODS
    assert_equal [ref::RefC], ref::Bar::USED_MODS
    assert_equal [ref::RefB, ref::RefA], ref::Combined::USED_MODS
  end

  def test_used_refinements
    ref = VisibleRefinements
    assert_equal [], Module.used_refinements
    assert_equal [ref::RefB::REF], ref::Foo::USED_REFS
    assert_equal [ref::RefC::REF], ref::Bar::USED_REFS
    assert_equal [ref::RefB::REF, ref::RefA::REF], ref::Combined::USED_REFS
  end

  def test_refinements
    int_refinement = nil
    str_refinement = nil
    m = Module.new {
      refine Integer do
        int_refinement = self
      end

      refine String do
        str_refinement = self
      end
    }
    assert_equal([int_refinement, str_refinement], m.refinements)
  end

  def test_target
    refinements = Module.new {
      refine Integer do
      end

      refine String do
      end
    }.refinements
    assert_equal(Integer, refinements[0].target)
    assert_equal(String, refinements[1].target)
  end

  def test_warn_setconst_in_refinmenet
    bug10103 = '[ruby-core:64143] [Bug #10103]'
    warnings = [
      "-:3: warning: not defined at the refinement, but at the outer class/module",
      "-:4: warning: not defined at the refinement, but at the outer class/module"
    ]
    assert_in_out_err([], <<-INPUT, [], warnings, bug10103)
      module M
        refine String do
          FOO = 123
          @@foo = 456
        end
      end
    INPUT
  end

  def test_symbol_proc
    assert_equal("FooExt#x", FooExtClient.map_x_on(Foo.new))
    assert_equal("Foo#x", FooExtClient.return_proc(&:x).(Foo.new))
  end

  def test_symbol_proc_with_block
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    bug = '[ruby-core:80219] [Bug #13325]'
    begin;
      module M
        refine Class.new do
        end
      end
      class C
        def call(a, x, &b)
          b.call(a, &x)
        end
      end
      o = C.new
      r = nil
      x = ->(z){r = z}
      assert_equal(42, o.call(42, x, &:tap))
      assert_equal(42, r)
      using M
      r = nil
      assert_equal(42, o.call(42, x, &:tap), bug)
      assert_equal(42, r, bug)
    end;
  end

  module AliasInSubclass
    class C
      def foo
        :original
      end
    end

    class D < C
      alias bar foo
    end

    module M
      refine D do
        def bar
          :refined
        end
      end
    end
  end

  def test_refine_alias_in_subclass
    assert_equal(:refined,
                 eval_using(AliasInSubclass::M, "AliasInSubclass::D.new.bar"))
  end

  def test_refine_with_prepend
    assert_separately([], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      bug = '[ruby-core:78073] [Bug #12920]'
      Integer.prepend(Module.new)
      Module.new do
        refine Integer do
          define_method(:+) {}
        end
      end
      assert_kind_of(Time, Time.now, bug)
    end;
  end

  def test_public_in_refine
    assert_separately([], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      bug12729 = '[ruby-core:77161] [Bug #12729]'

      class Cow
        private
        def moo() "Moo"; end
      end

      module PublicCows
        refine(Cow) {
          public :moo
        }
      end

      using PublicCows
      assert_equal("Moo", Cow.new.moo, bug12729)
    end;
  end

  def test_public_in_refine_for_method_in_superclass
    assert_separately([], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      bug21446 = '[ruby-core:122558] [Bug #21446]'

      class CowSuper
        private
        def moo() "Moo"; end
      end
      class Cow < CowSuper
      end

      module PublicCows
        refine(Cow) {
          public :moo
        }
      end

      using PublicCows
      assert_equal("Moo", Cow.new.moo, bug21446)
    end;
  end

  module SuperToModule
    class Parent
    end

    class Child < Parent
    end

    module FooBar
      refine Parent do
        def to_s
          "Parent"
        end
      end

      refine Child do
        def to_s
          super + " -> Child"
        end
      end
    end

    using FooBar
    def Child.test
      new.to_s
    end
  end

  def test_super_to_module
    bug = '[ruby-core:79588] [Bug #13227]'
    assert_equal("Parent -> Child", SuperToModule::Child.test, bug)
  end

  def test_include_refinement
    bug = '[ruby-core:79632] [Bug #13236] cannot include refinement module'
    r = nil
    m = Module.new do
      r = refine(String) {def test;:ok end}
    end
    assert_raise_with_message(TypeError, /refinement/, bug) do
      m.module_eval {include r}
    end
    assert_raise_with_message(TypeError, /refinement/, bug) do
      m.module_eval {prepend r}
    end
  end

  class ParentDefiningPrivateMethod
    private
    def some_inherited_method
    end
  end

  module MixinDefiningPrivateMethod
    private
    def some_included_method
    end
  end

  class SomeChildClassToRefine < ParentDefiningPrivateMethod
    include MixinDefiningPrivateMethod

    private
    def some_method
    end
  end

  def test_refine_inherited_method_with_visibility_changes
    Module.new do
      refine(SomeChildClassToRefine) do
        def some_inherited_method; end
        def some_included_method; end
        def some_method; end
      end
    end

    obj = SomeChildClassToRefine.new

    assert_raise_with_message(NoMethodError, /private/) do
      obj.some_inherited_method
    end

    assert_raise_with_message(NoMethodError, /private/) do
      obj.some_included_method
    end

    assert_raise_with_message(NoMethodError, /private/) do
      obj.some_method
    end
  end

  def test_refined_method_alias_warning
    c = Class.new do
      def t; :t end
      def f; :f end
    end
    Module.new do
      refine(c) do
        alias foo t
      end
    end
    assert_warning('', '[ruby-core:82385] [Bug #13817] refined method is not redefined') do
      c.class_eval do
        alias foo f
      end
    end
  end

  def test_using_wrong_argument
    bug = '[ruby-dev:50270] [Bug #13956]'
    pattern = /expected Module/
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    bug = ""#{bug.dump}
    pattern = /#{pattern}/
    begin;
      assert_raise_with_message(TypeError, pattern, bug) {
        using(1) do end
      }
    end;
    assert_separately([], "#{<<-"begin;"}\n#{<<-'end;'}")
    bug = ""#{bug.dump}
    pattern = /#{pattern}/
    begin;
      assert_raise_with_message(TypeError, pattern, bug) {
        Module.new {using(1) {}}
      }
    end;
  end

  class ToString
    c = self
    using Module.new {refine(c) {def to_s; "ok"; end}}
    def string
      "#{self}"
    end
  end

  def test_tostring
    assert_equal("ok", ToString.new.string)
  end

  class ToSymbol
    c = self
    using Module.new {refine(c) {def intern; "<#{upcase}>"; end}}
    def symbol
      :"#{@string}"
    end
    def initialize(string)
      @string = string
    end
  end

  def test_dsym_literal
    assert_equal(:foo, ToSymbol.new("foo").symbol)
  end

  module ToProc
    def self.call &block
      block.call
    end

    class ReturnProc
      c = self
      using Module.new {
        refine c do
          def to_proc
            proc { "to_proc" }
          end
        end
      }
      def call
        ToProc.call(&self)
      end
    end

    class ReturnNoProc
      c = self
      using Module.new {
        refine c do
          def to_proc
            true
          end
        end
      }

      def call
        ToProc.call(&self)
      end
    end

    class PrivateToProc
      c = self
      using Module.new {
        refine c do
          private
          def to_proc
            proc { "private_to_proc" }
          end
        end
      }

      def call
        ToProc.call(&self)
      end
    end


    class NonProc
      def call
        ToProc.call(&self)
      end
    end

    class MethodMissing
      def method_missing *args
        proc { "method_missing" }
      end

      def call
        ToProc.call(&self)
      end
    end

    class ToProcAndMethodMissing
      def method_missing *args
        proc { "method_missing" }
      end

      c = self
      using Module.new {
        refine c do
          def to_proc
            proc { "to_proc" }
          end
        end
      }

      def call
        ToProc.call(&self)
      end
    end

    class ToProcAndRefinements
      def to_proc
        proc { "to_proc" }
      end

      c = self
      using Module.new {
        refine c do
          def to_proc
            proc { "refinements_to_proc" }
          end
        end
      }

      def call
        ToProc.call(&self)
      end
    end
  end

  def test_to_proc
    assert_equal("to_proc", ToProc::ReturnProc.new.call)
    assert_equal("private_to_proc", ToProc::PrivateToProc.new.call)
    assert_raise(TypeError){ ToProc::ReturnNoProc.new.call }
    assert_raise(TypeError){ ToProc::NonProc.new.call }
    assert_equal("method_missing", ToProc::MethodMissing.new.call)
    assert_equal("to_proc", ToProc::ToProcAndMethodMissing.new.call)
    assert_equal("refinements_to_proc", ToProc::ToProcAndRefinements.new.call)
  end

  def test_unused_refinement_for_module
    bug14068 = '[ruby-core:83613] [Bug #14068]'
    assert_in_out_err([], <<-INPUT, ["M1#foo"], [], bug14068)
      module M1
        def foo
          puts "M1#foo"
        end
      end

      module M2
      end

      module UnusedRefinement
        refine(M2) do
          def foo
            puts "M2#foo"
          end
        end
      end

      include M1
      include M2
      foo()
    INPUT
  end

  def test_refining_module_repeatedly
    bug14070 = '[ruby-core:83617] [Bug #14070]'
    assert_in_out_err([], <<-INPUT, ["ok"], [], bug14070, timeout: 30)
      1000.times do
        Class.new do
          include Enumerable
        end

        Module.new do
          refine Enumerable do
            def foo
            end
          end
        end
      end
      puts "ok"
    INPUT
  end

  def test_call_method_in_unused_refinement
    bug15720 = '[ruby-core:91916] [Bug #15720]'
    assert_in_out_err([], <<-INPUT, ["ok"], [], bug15720)
      module M1
        refine Kernel do
          def foo
            'foo called!'
          end
        end
      end

      module M2
        refine Kernel do
          def bar
            'bar called!'
          end
        end
      end

      using M1

      foo

      begin
        bar
      rescue NameError
      end

      puts "ok"
    INPUT
  end

  def test_super_from_refined_module
    a = EnvUtil.labeled_module("A") do
      def foo;"[A#{super}]";end
    end
    b = EnvUtil.labeled_class("B") do
      def foo;"[B]";end
    end
    c = EnvUtil.labeled_class("C", b) do
      include a
      def foo;"[C#{super}]";end
    end
    d = EnvUtil.labeled_module("D") do
      refine(a) do
        def foo;end
      end
    end
    assert_equal("[C[A[B]]]", c.new.foo, '[ruby-dev:50390] [Bug #14232]')
    d
  end

  class RefineInUsing
    module M1
      refine RefineInUsing do
        def foo
          :ok
        end
      end
    end

    module M2
      using M1
      refine RefineInUsing do
        def call_foo
	  RefineInUsing.new.foo
        end
      end
    end

    using M2
    def self.test
      new.call_foo
    end
  end

  def test_refine_in_using
    assert_equal(:ok, RefineInUsing.test)
  end

  class Bug16242
    module OtherM
    end

    module M
      prepend OtherM

      refine M do
        def refine_method
          "refine_method"
        end
      end
      using M

      def hoge
        refine_method
      end
    end

    class X
      include M
    end
  end

  def test_refine_prepended_module
    assert_equal("refine_method", Bug16242::X.new.hoge)
  end

  module Bug13446
    module Enumerable
      def sum(*args)
        i = 0
        args.each { |arg| i += a }
        i
      end
    end

    using Module.new {
      refine Enumerable do
        alias :orig_sum :sum
      end
    }

    module Enumerable
      def sum(*args)
        orig_sum(*args)
      end
    end

    class GenericEnumerable
      include Enumerable
    end

    Enumerable.prepend(Module.new)
  end

  def test_prepend_refined_module
    assert_equal(0, Bug13446::GenericEnumerable.new.sum)
  end

  def test_unbound_refine_method
    a = EnvUtil.labeled_class("A") do
      def foo
        self.class
      end
    end
    b = EnvUtil.labeled_class("B")
    bar = EnvUtil.labeled_module("R") do
      break refine a do
        def foo
          super
        end
      end
    end
    assert_raise(TypeError) do
      bar.instance_method(:foo).bind(b.new)
    end
  end

  def test_define_method_with_method_of_refinement
    array_first = Array.instance_method(:first)
    refinement = nil
    Module.new { refinement = refine(Array) { define_method(:foo, array_first) } }
    foo = refinement.instance_method(:foo)

    # If this were allowed, then the method owner would leave no trace
    # that this method only works on arrays, and would then allow bind_call
    # without typecheck. [Bug #22781]
    assert_raise_with_message(TypeError, "bind argument must be a subclass of Array") do
      Module.new { define_method(:foo, foo) }
    end
  end

  def test_bind_method_of_refinement
    base = EnvUtil.labeled_class("Base")
    refined = EnvUtil.labeled_class("Refined", base)
    sub = EnvUtil.labeled_class("Sub", refined)
    mod = EnvUtil.labeled_module("Mod")
    of_class = of_module = nil
    EnvUtil.labeled_module("R") do
      of_class = refine(refined) { def foo = :of_class }
      of_module = refine(mod) { def foo = :of_module }
    end

    # A method of a refinement of a class binds to instances of the class
    # and of its subclasses.
    foo = of_class.instance_method(:foo)
    assert_equal(:of_class, foo.bind(refined.new).call)
    assert_equal(:of_class, foo.bind_call(refined.new))
    assert_equal(:of_class, foo.bind(sub.new).call)
    assert_equal(:of_class, foo.bind_call(sub.new))
    with_singleton_class = sub.new
    with_singleton_class.singleton_class
    assert_equal(:of_class, foo.bind_call(with_singleton_class))

    # Not to instances of a superclass, nor of an unrelated class.
    [base.new, Object.new, 1].each do |recv|
      message = "bind argument must be an instance of Refined"
      assert_raise_with_message(TypeError, message) { foo.bind(recv) }
      assert_raise_with_message(TypeError, message) { foo.bind_call(recv) }
    end

    # A method of a refinement of a module binds to any object, like other
    # methods from modules.
    foo = of_module.instance_method(:foo)
    [Object.new, 1, refined.new, Class.new { include mod }.new].each do |recv|
      assert_equal(:of_module, foo.bind(recv).call)
      assert_equal(:of_module, foo.bind_call(recv))
    end
  end

  def test_refine_frozen_class
    verbose_bak, $VERBOSE = $VERBOSE, nil
    singleton_class.instance_variable_set(:@x, self)
    class << self
      c = Class.new do
        def foo
          :cfoo
        end
      end
      foo = Module.new do
        refine c do
          def foo
            :rfoo
          end
        end
      end
      using foo
      @x.assert_equal(:rfoo, c.new.foo)
      c.freeze
      foo.module_eval do
        refine c do
          def foo
            :rfoo2
          end
          def bar
            :rbar
          end
        end
      end
      @x.assert_equal(:rfoo2, c.new.foo)
      @x.assert_equal(:rbar, c.new.bar, '[ruby-core:71391] [Bug #11669]')
    end
  ensure
    $VERBOSE = verbose_bak
  end

  # [Bug #17386]
  def test_prepended_with_method_cache
    foo = Class.new do
      def foo
        :Foo
      end
    end

    code = Module.new do
      def foo
        :Code
      end
    end

    _ext = Module.new do
      refine foo do
        def foo; end
      end
    end

    obj = foo.new

    assert_equal :Foo, obj.foo
    foo.prepend code
    assert_equal :Code, obj.foo
  end

  # [Bug #17417]
  def test_prepended_with_method_cache_17417
    assert_normal_exit %q{
      module M
        def hoge; end
      end

      module R
        refine Hash do
          def except *args; end
        end
      end

      h = {}
      h.method(:except) # put it on pCMC
      Hash.prepend(M)
      h.method(:except)
    }
  end

  def test_defining_after_cached
    klass = Class.new
    _refinement = Module.new { refine(klass) { def foo; end } }
    klass.new.foo rescue nil # cache the refinement method entry
    klass.define_method(:foo) { 42 }
    assert_equal(42, klass.new.foo)
  end

  # [Bug #17806]
  def test_two_refinements_for_prepended_class
    assert_normal_exit %q{
      module R1
        refine Hash do
          def foo; :r1; end
        end
      end

      class Hash
        prepend(Module.new)
      end

      class Hash
        def foo; end
      end

      {}.method(:foo) # put it on pCMC

      module R2
        refine Hash do
          def foo; :r2; end
        end
      end

      {}.foo
    }
  end

  # [Bug #17806]
  def test_redefining_refined_for_prepended_class
    klass = Class.new { def foo; end }
    _refinement = Module.new do
      refine(klass) { def foo; :refined; end }
    end
    klass.prepend(Module.new)
    klass.new.foo # cache foo
    klass.define_method(:foo) { :second }
    assert_equal(:second, klass.new.foo)
  end

  class Bug18180
    module M
      refine Array do
        def min; :min; end
        def max; :max; end
      end
    end

    using M

    def t
      [[1+0, 2, 4].min, [1, 2, 4].min, [1+0, 2, 4].max, [1, 2, 4].max]
    end
  end

  def test_refine_array_min_max
    assert_equal([:min, :min, :max, :max], Bug18180.new.t)
  end

  class Bug17822
    module Ext
      refine(Bug17822) do
        def foo = :refined
      end
    end

    private(def foo = :not_refined)

    module Client
      using Ext
      def self.call_foo
        Bug17822.new.foo
      end
    end
  end

  # [Bug #17822]
  def test_privatizing_refined_method
    assert_equal(:refined, Bug17822::Client.call_foo)
  end

  def test_ancestors
    refinement = nil
    as = nil
    Module.new do
      refine Array do
        refinement = self
        as = ancestors
      end
    end
    assert_equal([refinement], as, "[ruby-core:86949] [Bug #14744]")
  end

  module TestImport
    class A
      def foo
        "original"
      end
    end

    module B
      BAR = "bar"

      def bar
        "#{foo}:#{BAR}"
      end
    end

    module C
      refine A do
        import_methods B

        def foo
          "refined"
        end
      end
    end

    module UsingC
      using C

      def self.call_bar
        A.new.bar
      end
    end
  end

  def test_import_methods
    assert_equal("refined:bar", TestImport::UsingC.call_bar)

    assert_raise(ArgumentError) do
      Module.new do
        refine Integer do
          import_methods Enumerable
        end
      end
    end
  end

  # [Bug #22893]
  def test_import_methods_same_module_into_two_refinements
    definitions = <<~'RUBY'
      class C
        def name = "original"
      end

      module Greet
        def greet = name
      end

      module Rename
        def name = "refined"
      end

      module R1
        refine(C) { import_methods Greet }
      end

      module R2
        refine(C) { import_methods Greet, Rename }
      end

      module UseR1
        using R1
        def self.call = C.new.greet
      end

      module UseR2
        using R2
        def self.call = C.new.greet
      end
    RUBY

    # Run each order in its own process, since the first call fills the cache.
    assert_separately([], <<~RUBY)
      #{definitions}
      assert_equal(["original", "refined"], [UseR1.call, UseR2.call])
    RUBY

    assert_separately([], <<~RUBY)
      #{definitions}
      assert_equal(["refined", "original"], [UseR2.call, UseR1.call])
    RUBY
  end

  # [Bug #22893]
  def test_import_methods_does_not_share_caches_with_original
    [%w[Plain Using], %w[Using Plain]].each do |order|
      assert_separately([], <<~RUBY)
        module Greet
          def greet = [name, [1].map { name }]
        end

        class C
          include Greet
          def name = "original"
        end

        module R
          refine(C) do
            import_methods Greet
            def name = "refined"
          end
        end

        module Plain
          def self.call = C.new.greet
        end

        module Using
          using R
          def self.call = C.new.greet
        end

        expected = {"Plain" => ["original", ["original"]], "Using" => ["refined", ["refined"]]}
        #{order}.each do |name|
          assert_equal(expected[name], Object.const_get(name).call, name)
        end
      RUBY
    end
  end

  def test_import_methods_after_original_cached_refined_method
    assert_separately([], <<~'RUBY')
      class C
        def name = "original"
      end

      module Rename
        refine(C) { def name = "refined" }
      end

      module Greet
        using Rename
        def greet = name
      end

      class C
        include Greet
      end
      assert_equal(["refined"] * 2, 2.times.map { C.new.greet })

      module R
        refine(C) do
          import_methods Greet
          def name = "imported"
        end
      end

      module Using
        using R
        def self.call = C.new.greet
      end

      2.times do
        assert_equal("imported", Using.call)
        assert_equal("refined", C.new.greet)
      end
    RUBY
  end

  def test_import_methods_nested_iseqs
    assert_separately([], <<~'RUBY')
      class C
        def name = "original"
        def sup = "super"
      end

      module Nested
        def in_block = [1].map { [1].map { name } }.flatten
        def in_rescue = (raise "x" rescue name)
        def in_ensure
          result = []
          begin
          ensure
            result << name
          end
          result
        end
        def in_def
          def self.nested = name
          nested
        end
        def sup = super
      end

      mods = 3.times.map do |i|
        Module.new do
          refine(C) do
            import_methods Nested
            define_method(:name) { "refined#{i}" }
          end
        end
      end

      callers = mods.map do |mod|
        $mod = mod
        eval(<<~'CALLER', TOPLEVEL_BINDING.dup)
          Module.new do
            using $mod
            def self.call
              c = C.new
              [c.in_block, c.in_rescue, c.in_ensure, c.in_def, c.sup]
            end
          end
        CALLER
      end

      2.times do
        callers.each_with_index do |caller, i|
          n = "refined#{i}"
          assert_equal([[n], n, [n], n, "super"], caller.call)
        end
      end
    RUBY
  end

  def test_inherit_singleton_methods_of_module
    assert_equal([], Refinement.used_modules)
  end

  def test_inlinecache
    assert_separately([], <<-"end;")
      module R
        refine String do
          def to_s = :R
        end
      end

      2.times{|i|
        s = ''.to_s
        assert_equal '', s if i == 0
        assert_equal :R, s if i == 1
        using R            if i == 0
        assert_equal :R, ''.to_s
      }
    end;
  end

  def test_inline_cache_invalidation
    klass = Class.new do
      def cached_foo_callsite = foo

      def foo = :v1

      host = self
      @refinement = Module.new do
        refine(host) do
          def foo = :unused
        end
      end
    end

    obj = klass.new
    obj.cached_foo_callsite # prime cache
    klass.class_eval do
      def foo = :v2 # invalidate
    end
    assert_equal(:v2, obj.cached_foo_callsite)
  end

  # [Bug #20302]
  def test_multiple_refinements_for_same_module
    assert_in_out_err([], <<-INPUT, %w(:f2 :f1), [])
      module M1
        refine(Kernel) do
          def f1 = :f1
        end
      end

      module M2
        refine(Kernel) do
          def f2 = :f2
        end
      end

      class Foo
        using M1
        using M2

        def test
          p f2
          p f1
        end
      end

      Foo.new.test
    INPUT
  end

  def test_refined_module_method
    m = Module.new {
      x = Module.new {def qux;end}
      refine(x) {def qux;end}
      break x
    }
    extend m
    meth = method(:qux)
    assert_equal m, meth.owner
    assert_equal :qux, meth.name
  end

  def test_symbol_proc_from_using_scope
    # assert_separately to contain the side effects of refining Kernel
    assert_separately([], <<~RUBY)
      class RefinedScope
        using(Module.new { refine(Kernel) { def itself = 0 } })
        ITSELF = :itself.to_proc
      end

      assert_equal(1, RefinedScope::ITSELF[1], "[Bug #21265]")
    RUBY
  end

  def test_method_super_method_single_refinements
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      using M
      a = A.new
      m = a.method(:b)
      assert_equal("MA", a.b)
      assert_equal("MA", m.call)
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_multiple_refinements_with_activated_refinements_during_super
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      module N
        using M
        R = refine(A) { def b; "N" + super; end }
      end
      using M
      using N
      a = A.new
      m = a.method(:b)
      assert_equal("NMA", a.b)
      assert_equal("NMA", m.call)
      assert_equal(N::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_multiple_refinements_without_activated_refinements_during_super
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      module N
        R = refine(A) { def b; "N" + super; end }
      end
      using M
      using N
      a = A.new
      m = a.method(:b)
      assert_equal("NA", a.b)
      assert_equal("NA", m.call)
      assert_equal(N::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_unbound_method_super_method_single_refinements
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      using M
      m = A.instance_method(:b)
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_nonrefined_finds_refined_super
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      using M
      class B < A
        def b = "B" + super
      end
      b = B.new
      m = b.method(:b)
      assert_equal("BMA", b.b)
      assert_equal("BMA", m.call)
      assert_equal(B, m.owner)
      m = m.super_method
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_refined_finds_refined_method_in_superclass
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      class B < A
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      using M
      module N
        R = refine(B) { def b; "N" + super; end }
      end
      using N

      b = B.new
      m = b.method(:b)
      assert_equal("NMA", b.b)
      assert_equal("NMA", m.call)
      assert_equal(N::R, m.owner)
      assert_equal(B, m.owner.target)

      m = m.super_method
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_uses_cref_of_method_not_cref_of_caller
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      class B < A
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      module N
        R = refine(B) do
          using M
          def b; "N" + super; end
        end
      end
      using N

      b = B.new
      m = b.method(:b)
      assert_equal("NMA", b.b)
      assert_equal("NMA", m.call)
      assert_equal(N::R, m.owner)
      assert_equal(B, m.owner.target)

      m = m.super_method
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  def test_method_super_method_only_considers_activated_refinements
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      class B < A
        def b = "B" + super
      end
      module M
        R = refine(A){def b = "M" + super}
      end
      module N
        R = refine(B){def b = "N" + super}
      end

      module O
        using M
        using N

        b = B.new
        m = b.method(:b)
        assert_equal("NBA", b.b)
        assert_equal("NBA", m.call)
        assert_equal(N::R, m.owner)
        assert_equal(B, m.owner.target)

        m = m.super_method
        assert_equal(B, m.owner)
        m = m.super_method
        assert_equal(A, m.owner)
        assert_nil(m.super_method)
      end
    RUBY
  end

  def test_method_super_method_bmethod_finds_refinements
    assert_separately([], <<~RUBY)
      class A
        def b = "A"
      end
      module M
        R = refine(A) { def b; "M" + super; end }
      end
      using M
      class B < A
        define_method(:b) { "B" + super() }
      end

      b = B.new
      m = b.method(:b)
      assert_equal("BMA", b.b)
      assert_equal("BMA", m.call)
      assert_equal(B, m.owner)

      m = m.super_method
      assert_equal(M::R, m.owner)
      assert_equal(A, m.owner.target)

      m = m.super_method
      assert_equal(A, m.owner)
      assert_nil(m.super_method)
    RUBY
  end

  # Defining a method in a refinement also adds an entry to the refined class.
  # Once a second Ractor exists that happens with the VM lock held, where it must
  # neither assert nor warn (Warning.warn can run Ruby code).
  def test_refine_method_definition_after_ractor_created
    assert_separately([], <<~'RUBY', timeout: 60)
      Warning[:experimental] = false
      Ractor.new { 1 }.value
      Module.new { refine(Object) { def refined_after_ractor; end } }

      warnings = []
      Warning.singleton_class.prepend(Module.new {
        define_method(:warn) {|msg, **| warnings << msg }
      })
      verbose, $VERBOSE = $VERBOSE, true
      Module.new { refine(Object) { def respond_to?(*) = true } }
      $VERBOSE = verbose
      assert_equal(1, warnings.size, warnings)
      assert_match(/redefining Object#respond_to\? may cause infinite loop/, warnings[0])
    RUBY
  end

  # The first refined call through X lazily creates the module refinement iclass
  # cache on X's include iclass of M, here from a non-main Ractor.
  def test_module_refinement_iclass_cache_created_in_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module M
        refine M do
          def r = :refined
        end
        using M

        def call_r = r
      end

      class X
        include M
      end

      assert_equal(:refined, Ractor.new { X.new.call_r.tap { GC.start } }.value)
      GC.start
      assert_equal(:refined, X.new.call_r)
    RUBY
  end

  private

  def eval_using(mod, s)
    eval("using #{mod}; #{s}", Sandbox::BINDING)
  end
end
