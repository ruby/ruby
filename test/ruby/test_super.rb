# frozen_string_literal: false
require 'test/unit'

class TestSuper < Test::Unit::TestCase
  class Base
    def single(a) a end
    def double(a, b) [a,b] end
    def array(*a) a end
    def optional(a = 0) a end
    def keyword(**a) a end
    def forward(*a) a end
  end
  class Single1 < Base
    def single(*) super end
  end
  class Single2 < Base
    def single(a,*) super end
  end
  class Double1 < Base
    def double(*) super end
  end
  class Double2 < Base
    def double(a,*) super end
  end
  class Double3 < Base
    def double(a,b,*) super end
  end
  class Array1 < Base
    def array(*) super end
  end
  class Array2 < Base
    def array(a,*) super end
  end
  class Array3 < Base
    def array(a,b,*) super end
  end
  class Array4 < Base
    def array(a,b,c,*) super end
  end
  class Optional1 < Base
    def optional(a = 1) super end
  end
  class Optional2 < Base
    def optional(a, b = 1) super end
  end
  class Optional3 < Base
    def single(a = 1) super end
  end
  class Optional4 < Base
    def array(a = 1, *) super end
  end
  class Optional5 < Base
    def array(a = 1, b = 2, *) super end
  end
  class Keyword1 < Base
    def keyword(foo: "keyword1") super end
  end
  class Keyword2 < Base
    def keyword(foo: "keyword2")
      foo = "changed1"
      x = super
      foo = "changed2"
      y = super
      [x, y]
    end
  end
  class Forward < Base
    def forward(...)
      w = super()
      x = super
      y = super(...)
      a = 1
      z = super(a, ...)
      [w, x, y, z]
    end
  end

  def test_single1
    assert_equal(1, Single1.new.single(1))
  end
  def test_single2
    assert_equal(1, Single2.new.single(1))
  end
  def test_double1
    assert_equal([1, 2], Double1.new.double(1, 2))
  end
  def test_double2
    assert_equal([1, 2], Double2.new.double(1, 2))
  end
  def test_double3
    assert_equal([1, 2], Double3.new.double(1, 2))
  end
  def test_array1
    assert_equal([], Array1.new.array())
    assert_equal([1], Array1.new.array(1))
  end
  def test_array2
    assert_equal([1], Array2.new.array(1))
    assert_equal([1,2], Array2.new.array(1, 2))
  end
  def test_array3
    assert_equal([1,2], Array3.new.array(1, 2))
    assert_equal([1,2,3], Array3.new.array(1, 2, 3))
  end
  def test_array4
    assert_equal([1,2,3], Array4.new.array(1, 2, 3))
    assert_equal([1,2,3,4], Array4.new.array(1, 2, 3, 4))
  end
  def test_optional1
    assert_equal(9, Optional1.new.optional(9))
    assert_equal(1, Optional1.new.optional)
  end
  def test_optional2
    assert_raise(ArgumentError) do
      # call Base#optional with 2 arguments; the 2nd arg is supplied
      Optional2.new.optional(9)
    end
    assert_raise(ArgumentError) do
      # call Base#optional with 2 arguments
      Optional2.new.optional(9, 2)
    end
  end
  def test_optional3
    assert_equal(9, Optional3.new.single(9))
    # call Base#single with 1 argument; the arg is supplied
    assert_equal(1, Optional3.new.single)
  end
  def test_optional4
    assert_equal([1], Optional4.new.array)
    assert_equal([9], Optional4.new.array(9))
    assert_equal([9, 8], Optional4.new.array(9, 8))
  end
  def test_optional5
    assert_equal([1, 2], Optional5.new.array)
    assert_equal([9, 2], Optional5.new.array(9))
    assert_equal([9, 8], Optional5.new.array(9, 8))
    assert_equal([9, 8, 7], Optional5.new.array(9, 8, 7))
  end
  def test_keyword1
    assert_equal({foo: "keyword1"}, Keyword1.new.keyword)
    bug8008 = '[ruby-core:53114] [Bug #8008]'
    assert_equal({foo: bug8008}, Keyword1.new.keyword(foo: bug8008))
  end
  def test_keyword2
    assert_equal([{foo: "changed1"}, {foo: "changed2"}], Keyword2.new.keyword)
  end

  def test_super_in_keyword_default
    assert_ruby_status(["--parser=parse.y"], 'RubyVM::InstructionSequence.compile("def z(f:e, e:super[]) end")')
  end

  def test_super_in_keyword_default_forwarding
    assert_separately(["--parser=parse.y"], <<~'RUBY')
      class A
        def m(*, **kw)
          kw
        end
      end

      class B < A
        def m(a: 1, b: super)
          b
        end
      end

      assert_equal({a: 1, b: nil}, B.new.m)
      assert_equal(2, B.new.m(b: 2))

      class C < A
        def m(a: 1, required:, b: super, **kw)
          b
        end
      end

      assert_equal({a: 1, required: 2, b: nil, x: 3}, C.new.m(required: 2, x: 3))
      assert_equal(4, C.new.m(required: 2, b: 4, x: 3))

      class D < A
        def m(_a, _a: super)
          _a
        end
      end

      assert_equal({_a: 0}, D.new.m(0))
      assert_equal(0, D.new.m(0, _a: 2))
    RUBY
  end

  def test_forwardable(...)
    assert_equal([[],[],[],[1]], Forward.new.forward())
    assert_equal([[],[1,2],[1,2],[1,1,2]], Forward.new.forward(1,2))
    assert_equal([[],[:test],[:test],[1,:test]], Forward.new.forward(:test, ...))
  end

  def test_forwardable_super_to_uncached_method
    c = Class.new do
      def self.attr_accessor(...) = super
      def self.private(...) = super(...)
      def self.include(...) = super

      attr_accessor :a
      private :a=
      include Comparable
    end
    assert_send([c, :public_method_defined?, :a])
    assert_send([c, :private_method_defined?, :a=])
    assert_include(c.ancestors, Comparable)

    base = Class.new { def self.decl(...) = attr_reader(...) }
    d = Class.new(base) { def self.decl(*) = super; decl :b }
    assert_send([d, :method_defined?, :b])
  end

  class A
    def tt(aa)
      "A#tt"
    end

    def uu(a)
      class << self
        define_method(:tt) do |sym|
          super(sym)
        end
      end
    end
  end

  def test_define_method
    a = A.new
    a.uu(12)
    assert_equal("A#tt", a.tt(12), "[ruby-core:3856]")
    assert_raise_with_message(RuntimeError, /implicit argument passing of super from method defined by define_method/, "[ruby-core:24244]") {
      lambda {
        Class.new {
          define_method(:a) {super}
        }.new.a
      }.call
    }
  end

  def test_implicit_super_in_define_method_in_forwarding_method
    base = Class.new do
      def foo(*args) = args
    end
    c = Class.new(base) do
      def foo(...) = [1].flat_map { super }
      def define_foo(...) = self.class.define_method(:foo) { |*| super }
    end

    obj = c.new
    assert_equal([1, 2], obj.foo(1, 2))
    obj.define_foo(1, 2)
    assert_raise_with_message(RuntimeError, /implicit argument passing of super from method defined by define_method/) do
      obj.foo(3)
    end
  end

  def test_explicit_super_in_define_method_in_forwarding_method
    base = Class.new do
      def foo(*args) = args
    end
    c = Class.new(base) do
      def define_foo(...) = self.class.define_method(:foo) { |*| super(...) }
    end
    d = Class.new(c) do
      # The implicit super here must not make the one above implicit
      def define_foo(a, b) = super
    end

    obj = d.new
    obj.define_foo(1, 2)
    assert_equal([1, 2], obj.foo(3))
  end

  class SubSeq
    def initialize
      @first=11
      @first or fail
    end

    def subseq
      @first or fail
    end
  end

  class Indexed
    def subseq
      SubSeq.new
    end
  end

  Overlaid = proc do
    class << self
      def subseq
        super.instance_eval(& Overlaid)
      end
    end
  end

  def test_overlaid
    assert_nothing_raised('[ruby-dev:40959]') do
      overlaid = proc do |obj|
        def obj.reverse
          super
        end
      end
      overlaid.call(str = "123")
      overlaid.call([1,2,3])
      str.reverse
    end

    assert_nothing_raised('[ruby-core:27230]') do
      mid=Indexed.new
      mid.instance_eval(&Overlaid)
      mid.subseq
      mid.subseq
    end
  end

  module DoubleInclude
    class Base
      def foo
        [:Base]
      end
    end

    module Override
      def foo
        super << :Override
      end
    end

    class A < Base
    end

    class B < A
    end

    B.send(:include, Override)
    A.send(:include, Override)
  end

  def test_double_include
    assert_equal([:Base, :Override, :Override], DoubleInclude::B.new.foo, "[Bug #3351]")
  end

  module DoubleInclude2
    class Base
      def foo
        [:Base]
      end
    end

    module Override
      def foo
        super << :Override
      end
    end

    class A < Base
      def foo
        super << :A
      end
    end

    class B < A
      def foo
        super << :B
      end
    end

    B.send(:include, Override)
    A.send(:include, Override)
  end

  def test_double_include2
    assert_equal([:Base, :Override, :A, :Override, :B],
                 DoubleInclude2::B.new.foo)
  end

  def test_super_in_instance_eval
    super_class = EnvUtil.labeled_class("Super\u{30af 30e9 30b9}") {
      def foo
        return [:super, self]
      end
    }
    sub_class = EnvUtil.labeled_class("Sub\u{30af 30e9 30b9}", super_class) {
      def foo
        x = Object.new
        x.instance_eval do
          super()
        end
      end
    }
    obj = sub_class.new
    assert_raise_with_message(TypeError, /Sub\u{30af 30e9 30b9}/) do
      obj.foo
    end
  end

  def test_super_in_instance_eval_with_define_method
    super_class = EnvUtil.labeled_class("Super\u{30af 30e9 30b9}") {
      def foo
        return [:super, self]
      end
    }
    sub_class = EnvUtil.labeled_class("Sub\u{30af 30e9 30b9}", super_class) {
      define_method(:foo) do
        x = Object.new
        x.instance_eval do
          super()
        end
      end
    }
    obj = sub_class.new
    assert_raise_with_message(TypeError, /Sub\u{30af 30e9 30b9}/) do
      obj.foo
    end
  end

  def test_super_in_instance_eval_in_module
    super_class = EnvUtil.labeled_class("Super\u{30af 30e9 30b9}") {
      def foo
        return [:super, self]
      end
    }
    mod = EnvUtil.labeled_module("Mod\u{30af 30e9 30b9}") {
      def foo
        x = Object.new
        x.instance_eval do
          super()
        end
      end
    }
    sub_class = EnvUtil.labeled_class("Sub\u{30af 30e9 30b9}", super_class) {
      include mod
    }
    obj = sub_class.new
    assert_raise_with_message(TypeError, /Super\u{30af 30e9 30b9}/) do
      obj.foo
    end
  end

  def test_super_in_orphan_block
    super_class = EnvUtil.labeled_class("Super\u{30af 30e9 30b9}") {
      def foo
        return [:super, self]
      end
    }
    sub_class = EnvUtil.labeled_class("Sub\u{30af 30e9 30b9}", super_class) {
      def foo
        lambda { super() }
      end
    }
    obj = sub_class.new
    assert_equal([:super, obj], obj.foo.call)
  end

  def test_super_in_orphan_block_with_instance_eval
    super_class = EnvUtil.labeled_class("Super\u{30af 30e9 30b9}") {
      def foo
        return [:super, self]
      end
    }
    sub_class = EnvUtil.labeled_class("Sub\u{30af 30e9 30b9}", super_class) {
      def foo
        x = Object.new
        x.instance_eval do
          lambda { super() }
        end
      end
    }
    obj = sub_class.new
    assert_raise_with_message(TypeError, /Sub\u{30af 30e9 30b9}/) do
      obj.foo.call
    end
  end

  def test_super_in_kernel_eval
    # `Kernel.eval` with an explicit receiver runs the string with
    # `self` set to `Kernel`, so it switches `self` like instance_exec.
    klass = Class.new(Array) do
      def first = ::Kernel.eval("super")
      set_temporary_name("self=Kernel")
    end
    assert_raise_with_message(TypeError, /Module \(expected self=Kernel/) do
      klass.new.first
    end

    mod = Module.new do
      def first = ::Kernel.eval("super")

      def itself = ::Kernel.eval("super")
    end
    assert_raise_with_message(TypeError, /Module \(expected Array\)/) do
      mod.instance_method(:first).bind_call([])
    end

    # Control: Kernel is an Object, so Object methods are fine to run on it
    assert_same(Kernel, mod.instance_method(:itself).bind_call(Object.new))
  end

  def test_super_in_instance_exec_in_bound_module_method
    mod = Module.new do
      def first = 0x6f56.instance_exec { super }

      def itself = proc { super }
    end

    # [Bug #22562]
    assert_raise_with_message(TypeError, /Integer \(expected Array\)/) do
      mod.instance_method(:first).bind_call([])
    end

    # `super` lands in Kernel#itself, which any object can run
    array = []
    itself_super = mod.instance_method(:itself).bind_call(array)
    obj = Object.new
    assert_same(obj, obj.instance_exec(&itself_super))

    # Control: no self switching
    assert_same(array, itself_super.call)

    # Control: `self` switched to an array subclass instance
    array_sub_instance = Class.new(Array).new
    assert_same(array_sub_instance, array_sub_instance.instance_exec(&itself_super))
  end

  def test_super_in_instance_eval_string
    mod = Module.new do
      def first(new_self) = new_self.instance_eval("super()")
    end

    # [Bug #22562]
    assert_raise_with_message(TypeError, /Integer \(expected Array\)/) do
      mod.instance_method(:first).bind_call([], 0)
    end

    # Control: `self` switched to an array subclass instance
    array_sub = Class.new(Array).new.push(:elem)
    assert_equal(:elem, mod.instance_method(:first).bind_call([], array_sub))
  end

  def test_super_in_instance_exec_in_included_module_method
    mod = Module.new do
      attr_accessor :block_self

      def first = block_self.instance_exec { super }
    end
    array_sub = Class.new(Array) { include mod }
    receiver = array_sub.new

    # Has the module in its ancestry, but is not an array.
    receiver.block_self = Class.new { include mod }.new
    assert_raise_with_message(TypeError, /\(expected Array\)/) do
      receiver.first
    end

    # Control: fine to `super` into Array#first with an Array
    receiver.block_self = [:vanilla]
    assert_equal(:vanilla, receiver.first)

    # Control: has the module and `super` only finds methods for arrays
    receiver.block_self = Class.new(Array) { include mod }.new.push(:sibling)
    assert_equal(:sibling, receiver.first)
  end

  def test_super_in_instance_exec_in_module_included_into_included_module
    mod = Module.new do
      attr_accessor :block_self

      def first = block_self.instance_exec { super }
    end
    intermediary = Module.new
    array_sub = Class.new(Array) { include intermediary }
    # Include after `intermediary` is already in the ancestry of a class
    intermediary.include(mod)
    assert_equal([array_sub, intermediary, mod, Array], array_sub.ancestors.first(4))
    receiver = array_sub.new

    # Prior to the rule change from [Bug #22562], the error message
    # leaked a T_ICLASS (internal object) to user code.
    receiver.block_self = Class.new { include mod }.new
    assert_raise_with_message(TypeError, /\(expected Array\)/) do
      receiver.first
    end

    # Without the module
    receiver.block_self = Object.new
    assert_raise_with_message(TypeError, /Object \(expected Array\)/) do
      receiver.first
    end
  end

  def test_super_in_instance_exec_through_visibility_change_in_module
    mod = Module.new do
      attr_accessor :block_self

      def hash = block_self.instance_exec { super() }
    end
    # Changing the visibility of a method the module does not define
    # makes an entry that forwards to the next method in the ancestry.
    forwarder = Module.new { private :hash }
    array_sub = Class.new(Array) { include forwarder; include mod }
    assert_equal([array_sub, mod, forwarder, Array], array_sub.ancestors.first(4))
    receiver = array_sub.new

    receiver.block_self = 1
    assert_raise_with_message(TypeError, /Integer \(expected Array\)/) do
      receiver.hash
    end

    # Control: fine to `super` into Array#hash with an Array
    receiver.block_self = [:vanilla]
    assert_equal([:vanilla].hash, receiver.hash)
  end

  def test_super_in_instance_exec_in_extended_module_method
    # Singleton class variant of [Bug #22562]
    mod = Module.new do
      attr_accessor :block_self

      def first = block_self.instance_exec { super }
    end
    extended = [:extended].extend(mod)

    extended.block_self = Object.new.extend(mod)
    assert_raise_with_message(TypeError, /\(expected Array\)/) do
      extended.first
    end

    extended.block_self = [:other].extend(mod)
    assert_equal(:other, extended.first)
  end

  def test_super_in_instance_exec_in_prepended_module_method
    mod = Module.new do
      attr_accessor :block_self

      def first = block_self.instance_exec { super }
    end
    array_sub = Class.new(Array) do
      set_temporary_name("array_sub")
      prepend mod

      def first = [:array_sub, super]
    end
    receiver = array_sub.new

    # Cases of switched-self having `mod` in ancestry but are not
    # related to `array_sub`, where the super lands.
    [Class.new { include mod }, Class.new(Array) { prepend mod }].each do |klass|
      receiver.block_self = klass.new
      assert_raise_with_message(TypeError, /\(expected array_sub\)/) do
        receiver.first
      end
    end

    # Control: subclass of where `super` lands
    receiver.block_self = Class.new(array_sub).new.push(:prepended)
    assert_equal([:array_sub, :prepended], receiver.first)
  end

  def test_yielding_super
    a = Class.new { def yielder; yield; end }
    x = Class.new { define_singleton_method(:hello) { 'hi' } }
    y = Class.new(x) {
      define_singleton_method(:hello) {
        m = a.new
        m.yielder { super() }
      }
    }
    assert_equal 'hi', y.hello
  end

  def test_super_in_thread
    hoge = Class.new {
      def bar; 'hoge'; end
    }
    foo = Class.new(hoge) {
      def bar; Thread.new { super }.join.value; end
    }

    assert_equal 'hoge', foo.new.bar
  end

  def assert_super_in_block(type)
    bug7064 = '[ruby-core:47680]'
    assert_normal_exit "#{type} {super}", bug7064
  end

  def test_super_in_at_exit
    assert_super_in_block("at_exit")
  end
  def test_super_in_END
    assert_super_in_block("END")
  end

  def test_super_in_BEGIN
    assert_super_in_block("BEGIN")
  end

  class X
    def foo(*args)
      args
    end
  end

  class Y < X
    define_method(:foo) do |*args|
      super(*args)
    end
  end

  def test_super_splat
    # [ruby-list:49575]
    y = Y.new
    assert_equal([1, 2], y.foo(1, 2))
    assert_equal([1, false], y.foo(1, false))
    assert_equal([1, 2, 3, 4, 5], y.foo(1, 2, 3, 4, 5))
    assert_equal([false, true], y.foo(false, true))
    assert_equal([false, false], y.foo(false, false))
    assert_equal([1, 2, 3, false, 5], y.foo(1, 2, 3, false, 5))
  end

  def test_missing_super
    o = Class.new {def foo; super; end}.new
    e = assert_raise(NoMethodError) {o.foo}
    assert_same(o, e.receiver)
    assert_equal(:foo, e.name)
  end

  def test_missing_super_in_method_module
    bug9315 = '[ruby-core:59358] [Bug #9315]'
    a = Module.new do
      def foo
        super
      end
    end
    b = Class.new do
      include a
    end
    assert_raise(NoMethodError, bug9315) do
      b.new.method(:foo).call
    end
  end

  def test_module_super_in_method_module
    bug9315 = '[ruby-core:59589] [Bug #9315]'
    a = Module.new do
      def foo
        super
      end
    end
    c = Class.new do
      def foo
        :ok
      end
    end
    o = c.new.extend(a)
    assert_nothing_raised(NoMethodError, bug9315) do
      assert_equal(:ok, o.method(:foo).call, bug9315)
    end
  end

  def test_missing_super_in_module_unbound_method
    bug9377 = '[ruby-core:59619] [Bug #9377]'

    a = Module.new do
      def foo; super end
    end

    m = a.instance_method(:foo).bind(Object.new)
    assert_raise(NoMethodError, bug9377) do
      m.call
    end
  end

  def test_super_in_module_unbound_method
    bug9721 = '[ruby-core:61936] [Bug #9721]'

    a = Module.new do
      def foo(result)
        result << "A"
      end
    end

    b = Module.new do
      def foo(result)
        result << "B"
        super
      end
    end

    um = b.instance_method(:foo)

    m = um.bind(Object.new.extend(a))
    result = []
    assert_nothing_raised(NoMethodError, bug9721) do
      m.call(result)
    end
    assert_equal(%w[B A], result, bug9721)

    bug9740 = '[ruby-core:62017] [Bug #9740]'

    b.module_eval do
      define_method(:foo) do |res|
        um.bind(self).call(res)
      end
    end

    result.clear
    o = Object.new.extend(a).extend(b)
    assert_nothing_raised(NoMethodError, SystemStackError, bug9740) do
      o.foo(result)
    end
    assert_equal(%w[B A], result, bug9721)
  end

  # [Bug #18329]
  def test_super_missing_prepended_module
    a = Module.new do
      def probe(*methods)
        prepend(probing_module(methods))
      end

      def probing_module(methods)
        Module.new do
          methods.each do |method|
            define_method(method) do |*args, **kwargs, &block|
              super(*args, **kwargs, &block)
            end
          end
        end
      end
    end

    b = Class.new do
      extend a

      probe :danger!, :missing

      def danger!; end
    end

    o = b.new
    o.danger!
    begin
      original_gc_stress = GC.stress
      GC.stress = true
      2.times { o.missing rescue NoMethodError }
    ensure
      GC.stress = original_gc_stress
    end
  end

  def test_zsuper_kw_splat_not_mutable
    extend(Module.new{def a(**k) k[:a] = 1 end})
    extend(Module.new do
      def a(**k)
        before = k.dup
        super
        [before, k]
      end
    end)
    assert_equal(*a)
  end

  def test_zsuper_keyword_parameters
    parent = Module.new do
      def kw(**k)
        result = [k.dup, k.frozen?, Hash.ruby2_keywords_hash?(k)]
        k[:c] = 3
        result
      end
    end
    extend(parent)
    extend(Module.new do
      def kw(a:, b: 2)
        a += 10
        super
      end
    end)
    assert_equal([{a: 11, b: 2}, false, false], kw(a: 1))
    assert_equal([{a: 11, b: 5}, false, false], kw(a: 1, b: 5))
  end

  def test_zsuper_repeated_underscore_keyword_parameters
    extend(Module.new{def kw(_a:) _a end})
    extend(Module.new{def kw(_a: 1, _a: 2) super end})
    assert_equal(1, kw)

    assert_normal_exit(<<~RUBY)
      5.times { RubyVM::InstructionSequence.compile("def f(_a: 1, _a: 2) = super") }
      GC.start
    RUBY
  end

  def test_zsuper_in_optional_parameter_default_with_keywords
    assert_separately([], <<~'RUBY')
      code = <<~'CODE'
        c = Class.new(Class.new { def g = :ok }) do
          def g(x = super, a: 1) = x
        end
        c.new.g
      CODE
      run = ->(&b) { [:ok, b.call] rescue [:error, $!.message] }
      expected = run.call { eval(code) }
      binary = RubyVM::InstructionSequence.compile(code).to_binary
      assert_equal(expected, run.call { RubyVM::InstructionSequence.load_from_binary(binary).eval })
    RUBY
  end

  def test_from_eval
    bug10263 = '[ruby-core:65122] [Bug #10263a]'
    a = Class.new do
      def foo
        "A"
      end
    end
    b = Class.new(a) do
      def foo
        binding.eval("super")
      end
    end
    assert_equal("A", b.new.foo, bug10263)
  end

  def test_super_with_block
    a = Class.new do
      def foo
        yield
      end
    end

    b = Class.new(a) do
      def foo
        super{
          "b"
        }
      end
    end

    assert_equal "b", b.new.foo{"c"}
  end

  def test_public_zsuper_with_prepend
    bug12876 = '[ruby-core:77784] [Bug #12876]'
    m = EnvUtil.labeled_module("M")
    c = EnvUtil.labeled_class("C") {prepend m; public :initialize}
    o = assert_nothing_raised(Timeout::Error, bug12876) {
      Timeout.timeout(3) {c.new}
    }
    assert_instance_of(c, o)
    m.module_eval {def initialize; raise "exception in M"; end}
    assert_raise_with_message(RuntimeError, "exception in M") {
      c.new
    }
  end

  def test_super_with_included_prepended_module_method_caching_bug_20716
    a = Module.new do
      def test(*args)
        super
      end
    end

    b = Module.new do
      def test(a)
        a
      end
    end

    c = Class.new

    b.prepend(a)
    c.include(b)

    assert_equal(1, c.new.test(1))

    b.class_eval do
      begin
        verbose_bak, $VERBOSE = $VERBOSE, nil
        def test
          :test
        end
      ensure
        $VERBOSE = verbose_bak
      end
    end

    assert_equal(:test, c.new.test)
  end

  def test_super_with_prepended_module_after_include_method_caching
    m = Module.new do
      def test
        :m
      end
    end

    c = Class.new { include m }

    m.prepend(Module.new do
      def test
        super
      end
    end)

    # prime the super call-site cache through the prepended module
    assert_equal(:m, c.new.test)

    m.class_eval do
      begin
        verbose_bak, $VERBOSE = $VERBOSE, nil
        def test
          :redefined
        end
      ensure
        $VERBOSE = verbose_bak
      end
    end

    assert_equal(:redefined, c.new.test)
  end

  class TestFor_super_with_modified_rest_parameter_base
    def foo *args
      args
    end
  end

  class TestFor_super_with_modified_rest_parameter < TestFor_super_with_modified_rest_parameter_base
    def foo *args
      args = 13
      super
    end
  end
  def test_super_with_modified_rest_parameter
    assert_equal [13], TestFor_super_with_modified_rest_parameter.new.foo
  end

  def test_super_with_define_method
    superklass1 = Class.new do
      def foo; :foo; end
      def bar; :bar; end
      def boo; :boo; end
    end
    superklass2 = Class.new(superklass1) do
      alias baz boo
      def boo; :boo2; end
    end
    subklass = Class.new(superklass2)
    [:foo, :bar, :baz, :boo].each do |sym|
      subklass.define_method(sym){ super() }
    end
    assert_equal :foo, subklass.new.foo
    assert_equal :bar, subklass.new.bar
    assert_equal :boo, subklass.new.baz
    assert_equal :boo2, subklass.new.boo
  end

  def test_super_attr_writer # [Bug #16785]
    writer_class = Class.new do
      attr_writer :test
    end
    superwriter_class = Class.new(writer_class) do
      def initialize
        @test = 1 # index: 1
      end

      def test=(test)
        super(test)
      end
    end
    inherited_class = Class.new(superwriter_class) do
      def initialize
        @a = nil
        @test = 2 # index: 2
      end
    end

    superwriter = superwriter_class.new
    superwriter.test = 3 # set ic->index of superwriter_class#test= to 1

    inherited = inherited_class.new
    inherited.test = 4 # it may set 4 to index=1 while it should be index=2

    assert_equal 3, superwriter.instance_variable_get(:@test)
    assert_equal 4, inherited.instance_variable_get(:@test)
  end

  def test_super_attr_reader
    reader_class = Class.new do
      attr_reader :test
    end
    superreader_class = Class.new(reader_class) do
      def initialize
        @test = 1 # index: 1
      end

      def test
        super
      end
    end
    inherited_class = Class.new(superreader_class) do
      def initialize
        @a = nil
        @test = 2 # index: 2
      end
    end

    superreader = superreader_class.new
    assert_equal 1, superreader.test # set ic->index of superreader_class#test to 1

    inherited = inherited_class.new
    assert_equal 2, inherited.test # it may read index=1 while it should be index=2
  end

  def test_define_initialize_in_basic_object
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      class ::BasicObject
        alias_method :initialize, :initialize
        def initialize
          @bug = "[Bug #21992]"
        end
      end

      assert_not_nil Object.new
    end;
  end

  def test_super_in_basic_object
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      class ::BasicObject
        def no_super
          super()
        rescue ::NameError
          :ok
        end
      end

      assert_equal :ok, "[Bug #21694]".no_super

      class ::BasicObject
        def no_super_error
          super()
        rescue ::NameError => e
          e
        end
      end

      e = "".no_super_error
      assert_instance_of NoMethodError, e
      assert_match(/\Asuper: no superclass method 'no_super_error'/, e.message)
    end;
  end

  def test_rb_call_super_kw_in_basic_object
    # [Bug #22806]
    assert_separately(["-r-test-/rb_call_super_kw"], <<~'RUBY')
      BasicObject.define_method(:m, Bug::RbCallSuperKw.instance_method(:m))
      assert_raise_with_message(NoMethodError, /\Asuper: no superclass method 'm'/) do
        BasicObject.new.__send__(:m)
      end
    RUBY
  end
end
