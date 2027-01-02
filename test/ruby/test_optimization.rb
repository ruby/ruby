# frozen_string_literal: false
require 'test/unit'
require 'objspace'

class TestRubyOptimization < Test::Unit::TestCase
  def assert_redefine_method(klass, method, code, msg = nil)
    assert_separately([], "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      class #{klass}
        undef #{method}
        def #{method}(*args)
          args[0]
        end
      end
      #{code}
    end;
  end

  def assert_performance_warning(klass, method)
    assert_in_out_err([], "#{<<-"begin;"}\n#{<<~"end;"}", [], ["-:4: warning: Redefining '#{klass}##{method}' disables interpreter and JIT optimizations"])
    begin;
      Warning[:performance] = true
      class #{klass}
        undef #{method}
        def #{method}
        end
      end
    end;
  end

  # Once a second Ractor exists, methods are defined under the VM lock, and the
  # warning has to wait until it is released: Warning.warn can run Ruby code.
  def assert_performance_warning_after_ractor(line, code)
    assert_in_out_err([], "#{<<-"begin;"}\n#{<<~"end;"}", [], ["-:#{line}: warning: Redefining 'Integer#+' disables interpreter and JIT optimizations"])
    begin;
      Warning[:experimental] = false
      Warning[:performance] = true
      Ractor.new {}.join
      #{code}
    end;
  end

  def test_performance_warning_after_ractor_created
    assert_performance_warning_after_ractor(6, <<~'RUBY')
      class Integer
        undef +
        def +(other) = other
      end
    RUBY
  end

  def test_performance_warning_after_ractor_created_refinement
    assert_performance_warning_after_ractor(5, <<~'RUBY')
      Module.new { refine(Integer) { def +(other) = other } }
    RUBY
  end

  def test_performance_warning_after_ractor_created_prepend
    assert_performance_warning_after_ractor(5, <<~'RUBY')
      Integer.prepend(Module.new { def +(other) = other })
    RUBY
  end

  def disasm(name)
    RubyVM::InstructionSequence.of(method(name)).disasm
  end

  def test_fixnum_plus
    assert_equal 21, 10 + 11
    assert_redefine_method('Integer', '+', 'assert_equal 11, 10 + 11')
    assert_performance_warning('Integer', '+')
  end

  def test_fixnum_minus
    assert_equal 5, 8 - 3
    assert_redefine_method('Integer', '-', 'assert_equal 3, 8 - 3')
    assert_performance_warning('Integer', '-')
  end

  def test_fixnum_mul
    assert_equal 15, 3 * 5
    assert_redefine_method('Integer', '*', 'assert_equal 5, 3 * 5')
    assert_performance_warning('Integer', '*')
  end

  def test_fixnum_div
    assert_equal 3, 15 / 5
    assert_redefine_method('Integer', '/', 'assert_equal 5, 15 / 5')
    assert_performance_warning('Integer', '/')
  end

  def test_fixnum_mod
    assert_equal 1, 8 % 7
    assert_redefine_method('Integer', '%', 'assert_equal 7, 8 % 7')
    assert_performance_warning('Integer', '%')
  end

  def test_fixnum_eq
    assert_equal true, 1 == 1
    assert_equal true, 1 == 1.0
    assert_redefine_method('Integer', '==', 'assert_equal 2, 1 == 2')
    assert_performance_warning('Integer', '==')
  end

  def test_fixnum_lt
    assert_equal true, 1 < 2
    assert_redefine_method('Integer', '<', 'assert_equal 2, 1 < 2')
    assert_performance_warning('Integer', '<')
  end

  def test_fixnum_le
    assert_equal true, 1 <= 2
    assert_redefine_method('Integer', '<=', 'assert_equal 2, 1 <= 2')
    assert_performance_warning('Integer', '<=')
  end

  def test_fixnum_gt
    assert_equal false, 1 > 2
    assert_redefine_method('Integer', '>', 'assert_equal 2, 1 > 2')
    assert_performance_warning('Integer', '>')
  end

  def test_fixnum_ge
    assert_equal false, 1 >= 2
    assert_redefine_method('Integer', '>=', 'assert_equal 2, 1 >= 2')
    assert_performance_warning('Integer', '>=')
  end

  def test_float_plus
    assert_equal 4.0, 2.0 + 2.0
    assert_redefine_method('Float', '+', 'assert_equal 2.0, 2.0 + 2.0')
    assert_performance_warning('Float', '+')
  end

  def test_float_minus
    assert_equal 4.0, 2.0 + 2.0
    assert_redefine_method('Float', '-', 'assert_equal 2.0, 4.0 - 2.0')
    assert_performance_warning('Float', '-')
  end

  def test_float_mul
    assert_equal 29.25, 4.5 * 6.5
    assert_redefine_method('Float', '*', 'assert_equal 6.5, 4.5 * 6.5')
    assert_performance_warning('Float', '*')
  end

  def test_float_div
    assert_in_delta 0.63063063063063063, 4.2 / 6.66
    assert_redefine_method('Float', '/', 'assert_equal 6.66, 4.2 / 6.66', "[Bug #9238]")
    assert_performance_warning('Float', '/')
  end

  def test_float_eq
    assert_equal true, 1 == 1.0
    assert_equal true, 1.0 == 1
    assert_equal false, Float::NAN == Float::NAN
    assert_redefine_method('Float', '==', 'assert_equal 2.2, 1.1 == 2.2')
    assert_performance_warning('Float', '==')
  end

  def test_float_lt
    assert_equal true, 1.1 < 2.2
    assert_redefine_method('Float', '<', 'assert_equal 2.2, 1.1 < 2.2')
    assert_performance_warning('Float', '<')
  end

  def test_float_le
    assert_equal true, 1.1 <= 2.2
    assert_redefine_method('Float', '<=', 'assert_equal 2.2, 1.1 <= 2.2')
    assert_performance_warning('Float', '<=')
  end

  def test_float_gt
    assert_equal false, 1.1 > 2.2
    assert_redefine_method('Float', '>', 'assert_equal 2.2, 1.1 > 2.2')
    assert_performance_warning('Float', '>')
  end

  def test_float_ge
    assert_equal false, 1.1 >= 2.2
    assert_redefine_method('Float', '>=', 'assert_equal 2.2, 1.1 >= 2.2')
    assert_performance_warning('Float', '>=')
  end

  def test_float_to_s_memsize
    assert_equal ObjectSpace.memsize_of("0.0"), ObjectSpace.memsize_of(0.0.to_s)
  end

  def test_string_eq
    assert_equal true, "a" == "a"
    assert_equal true, "a".freeze == "a".freeze
    assert_redefine_method('String', '==', 'assert_equal "b", "a".freeze == "b".freeze')
    assert_performance_warning('String', '==')
  end

  def test_string_length
    assert_equal 6, "string".length
    assert_redefine_method('String', 'length', 'assert_nil "string".length')
    assert_performance_warning('String', 'length')
  end

  def test_string_size
    assert_equal 6, "string".size
    assert_redefine_method('String', 'size', 'assert_nil "string".size')
    assert_performance_warning('String', 'size')
  end

  def test_string_empty?
    assert_equal true, "".empty?
    assert_equal false, "string".empty?
    assert_redefine_method('String', 'empty?', 'assert_nil "string".empty?')
    assert_performance_warning('String', 'empty?')
  end

  def test_string_plus
    assert_equal "", "" + ""
    assert_equal "x", "x" + ""
    assert_equal "x", "" + "x"
    assert_equal "ab", "a" + "b"
    assert_redefine_method('String', '+', 'assert_equal "b", "a" + "b"')
    assert_performance_warning('String', '+')
  end

  def test_string_succ
    assert_equal 'b', 'a'.succ
    assert_equal 'B', 'A'.succ
    assert_performance_warning('String', 'succ')
  end

  def test_string_format
    assert_equal '2', '%d' % 2
    assert_redefine_method('String', '%', 'assert_equal 2, "%d" % 2')
    assert_performance_warning('String', '%')
  end

  def test_string_freeze
    assert_equal "foo", "foo".freeze
    assert_equal "foo".freeze.object_id, "foo".freeze.object_id
    assert_redefine_method('String', 'freeze', 'assert_nil "foo".freeze')
    assert_performance_warning('String', 'freeze')
  end

  def test_string_uminus
    assert_same "foo".freeze, -"foo"
    assert_redefine_method('String', '-@', 'assert_nil(-"foo")')
    assert_performance_warning('String', '-@')
  end

  def test_sym_eq
    assert_equal true, :a == :a
    assert_redefine_method('Symbol', '==', 'assert_equal :b, :a == :b')
    assert_performance_warning('Symbol', '==')
  end

  def test_array_min
    assert_equal 1, [1, 2, 4].min
    assert_redefine_method('Array', 'min', 'assert_nil([1, 2, 4].min)')
    assert_redefine_method('Array', 'min', 'assert_nil([1 + 0, 2, 4].min)')
    assert_performance_warning('Array', 'min')
  end

  def test_array_max
    assert_equal 4, [1, 2, 4].max
    assert_redefine_method('Array', 'max', 'assert_nil([1, 2, 4].max)')
    assert_redefine_method('Array', 'max', 'assert_nil([1 + 0, 2, 4].max)')
    assert_performance_warning('Array', 'max')
  end

  def test_array_hash
    assert_performance_warning('Array', 'hash')
  end

  def test_nil_eq
    assert_equal true, nil == nil
    assert_redefine_method('NilClass', '==', 'assert_equal 1, nil == 1')
    assert_performance_warning('NilClass', '==')
  end

  def test_true_eq
    assert_equal true, true == true
    assert_redefine_method('TrueClass', '==', 'assert_equal 1, true == 1')
    assert_performance_warning('TrueClass', '==')
  end

  def test_false_eq
    assert_equal true, false == false
    assert_redefine_method('FalseClass', '==', 'assert_equal 1, false == 1')
    assert_performance_warning('FalseClass', '==')
  end

  def test_trace_optimized_methods
    bug14870 = "[ruby-core:87638]"
    expected = [:-@, :max, :min, :+, :-, :*, :/, :%, :==, :<, :<=, :>, :>=, :<<,
                :&, :|, :[], :[]=, :length, :empty?, :nil?, :succ, :!, :=~]
    [:c_call, :c_return].each do |type|
      methods = []
      tp = TracePoint.new(type) { |tp| methods << tp.method_id if tp.path == __FILE__ }
      tp.enable do
        x = "a"; x = -x
        [1].max
        [1].min
        x = 42 + 2
        x = 42 - 2
        x = 42 * 2
        x = 42 / 2
        x = 42 % 2
        y = x == 42
        y = x < 42
        y = x <= 42
        y = x > 42
        y = x >= 42
        x = x << 1
        x = x & 1
        x = x | 1
        x = []; x[1]
        x[1] = 2
        x.length
        x.empty?
        x.nil?
        x = 1; x.succ
        !x
        x = 'a'; x =~ /a/
        x = y
      end
      assert_equal(expected, methods, bug14870)
    end

    # ZJIT replaces != with a Ruby definition that has a source location;
    # the C definition has none.
    method_path = BasicObject.instance_method(:!=).source_location&.first
    events = []
    tp = TracePoint.new(:call, :return, :c_call, :c_return) do |tp|
      if [:!=, :==].include?(tp.method_id) && [__FILE__, method_path].include?(tp.path)
        events << [tp.event, tp.method_id, tp.path]
      end
    end
    tp.enable do
      x = 1
      x != 42
    end

    if method_path
      # With ZJIT enabled, != is defined in Ruby. Its call/return events and
      # the C events from == use the built-in Ruby source location.
      expected = [[:call, :!=, method_path], [:c_call, :==, method_path],
                  [:c_return, :==, method_path], [:return, :!=, method_path]]
    else
      # The C definition of != calls the C == method, so all events use the
      # Ruby caller's source location.
      expected = [[:c_call, :!=, __FILE__], [:c_call, :==, __FILE__],
                  [:c_return, :==, __FILE__], [:c_return, :!=, __FILE__]]
    end
    assert_equal(expected, events, bug14870)
  end

  def test_string_freeze_saves_memory
    n = 16384
    data = '.'.freeze
    r, w = IO.pipe
    w.write data

    s = r.readpartial(n, '')
    assert_operator ObjectSpace.memsize_of(s), :>=, n,
      'IO buffer NOT resized prematurely because will likely be reused'

    s.freeze
    assert_equal ObjectSpace.memsize_of(data), ObjectSpace.memsize_of(s),
      'buffer resized on freeze since it cannot be written to again'
  ensure
    r.close if r
    w.close if w
  end

  def test_string_eq_neq
    %w(== !=).each do |m|
      assert_redefine_method('String', m, <<-end)
        assert_equal :b, ("a" #{m} "b").to_sym
        b = 'b'
        assert_equal :b, ("a" #{m} b).to_sym
        assert_equal :b, (b #{m} "b").to_sym
      end
    end

    assert_performance_warning('String', '==')
  end

  def test_string_ltlt
    assert_equal "", "" << ""
    assert_equal "x", "x" << ""
    assert_equal "x", "" << "x"
    assert_equal "ab", "a" << "b"
    assert_redefine_method('String', '<<', 'assert_equal "b", "a" << "b"')
    assert_performance_warning('String', '<<')
  end

  def test_fixnum_and
    assert_equal 1, 1&3
    assert_redefine_method('Integer', '&', 'assert_equal 3, 1&3')
    assert_performance_warning('Integer', '&')
  end

  def test_fixnum_or
    assert_equal 3, 1|3
    assert_redefine_method('Integer', '|', 'assert_equal 1, 3|1')
    assert_performance_warning('Integer', '|')
  end

  def test_array_plus
    assert_equal [1,2], [1]+[2]
    assert_redefine_method('Array', '+', 'assert_equal [2], [1]+[2]')
    assert_performance_warning('Array', '+')
  end

  def test_array_minus
    assert_equal [2], [1,2] - [1]
    assert_redefine_method('Array', '-', 'assert_equal [1], [1,2]-[1]')
    assert_performance_warning('Array', '-')
  end

  def test_array_length
    assert_equal 0, [].length
    assert_equal 3, [1,2,3].length
    assert_redefine_method('Array', 'length', 'assert_nil([].length); assert_nil([1,2,3].length)')
    assert_performance_warning('Array', 'length')
  end

  def test_array_empty?
    assert_equal true, [].empty?
    assert_equal false, [1,2,3].empty?
    assert_redefine_method('Array', 'empty?', 'assert_nil([].empty?); assert_nil([1,2,3].empty?)')
    assert_performance_warning('Array', 'empty?')
  end

  def test_hash_length
    assert_equal 0, {}.length
    assert_equal 1, {1=>1}.length
    assert_redefine_method('Hash', 'length', 'assert_nil({}.length); assert_nil({1=>1}.length)')
    assert_performance_warning('Hash', 'length')
  end

  def test_hash_empty?
    assert_equal true, {}.empty?
    assert_equal false, {1=>1}.empty?
    assert_redefine_method('Hash', 'empty?', 'assert_nil({}.empty?); assert_nil({1=>1}.empty?)')
    assert_performance_warning('Hash', 'empty?')
  end

  def test_hash_aref_with
    h = { "foo" => 1 }
    assert_equal 1, h["foo"]
    assert_redefine_method('Hash', '[]', "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      h = { "foo" => 1 }
      assert_equal "foo", h["foo"]
    end;
    assert_performance_warning('Hash', '[]')
  end

  def test_hash_aset_with
    h = {}
    assert_equal 1, h["foo"] = 1
    assert_redefine_method('Hash', '[]=', "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      h = {}
      assert_equal 1, h["foo"] = 1, "assignment always returns value set"
      assert_nil h["foo"]
    end;
    assert_performance_warning('Hash', '[]=')
  end

  def test_hash_new
    assert_equal({}, Hash.new)
    assert_separately([], "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      class << Hash
        undef new
        def new(*) = :redefined
      end
      assert_equal(:redefined, Hash.new)
      assert_equal(:redefined, Hash.new(capacity: 3))
    end;
    assert_separately([], "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      Hash.singleton_class.prepend(Module.new { def new(*) = :prepended })
      assert_equal(:prepended, Hash.new)
    end;
  end

  def test_opt_new_private_new
    assert_in_out_err([], "#{<<-"begin;"}\n#{<<~"end;"}", %w[NoMethodError NoMethodError NoMethodError NoMethodError {} x])
    begin;
      class Hash; private_class_method :new; end
      class String; private_class_method :new; end
      begin; Hash.new; rescue NoMethodError => e; puts e.class; end
      begin; Hash.new(capacity: 3); rescue NoMethodError => e; puts e.class; end
      begin; String.new; rescue NoMethodError => e; puts e.class; end
      begin; String.new("x", capacity: 8); rescue NoMethodError => e; puts e.class; end
      def Hash.build = new
      def String.build = new("x")
      puts Hash.build.inspect
      puts String.build
    end;
    assert_in_out_err([], "#{<<-"begin;"}\n#{<<~"end;"}", %w[NoMethodError Object])
    begin;
      class Class; private :new; end
      begin; Object.new; rescue NoMethodError => e; puts e.class; end
      def Object.build = new
      puts Object.build.class
    end;
    assert_in_out_err([], "#{<<-"begin;"}\n#{<<~"end;"}", %w[NoMethodError])
    begin;
      class << Hash; protected :new; end
      begin; Hash.new; rescue NoMethodError => e; puts e.class; end
    end;
  end

  class MyObj
    def ==(other)
      true
    end
  end

  def test_eq
    assert_equal true, nil == nil
    assert_equal true, 1 == 1
    assert_equal true, 'string' == 'string'
    assert_equal true, 1 == MyObj.new
    assert_equal false, nil == MyObj.new
    assert_equal true, MyObj.new == 1
    assert_equal true, MyObj.new == nil
  end

  def test_newhash_eq_and_hash_redefinition
    assert_separately([], <<~'RUBY')
      $VERBOSE = false

      [Symbol, String].each do |klass|
        klass.class_eval do
          def hash
            raise NotImplementedError, "Unexpected call to #{self.class.name}#hash"
          end

          def eql?(_other)
            raise NotImplementedError, "Unexpected call to #{self.class.name}#eql?"
          end

          def ==(_other)
            raise NotImplementedError, "Unexpected call to #{self.class.name}#=="
          end
        end
      end

      base = 0
      hash = { # newhash insns
        "a" => base + 1,
        "b" => base + 2,
        "c" => base + 3,
        "d" => base + 4,
        "e" => base + 5,
        "f" => base + 6,
        "g" => base + 7,
        "h" => base + 8,
      }
      assert_equal 8, hash.size

      1000.times do |i|
        # hash being an ar_table with 1-byte hints, we have a high chance to run into a collision
        assert_equal false, hash.key?(i.to_s)
      end

      hash = { # newhash insns
      :a => base + 1,
      "b".to_sym => base + 2,
      :c => base + 3,
      "d".to_sym => base + 4,
      :e => base + 5,
      "f".to_sym => base + 6,
      :g => base + 7,
      "h".to_sym => base + 8,
    }
    assert_equal 8, hash.size

    1000.times do |i|
      # hash being an ar_table with 1-byte hints, we have a high chance to run into a collision
      assert_equal false, hash.key?(i.to_s.to_sym)
    end

    RUBY
  end

  def self.tailcall(klass, src, file = nil, path = nil, line = nil, tailcall: true)
    unless file
      loc, = caller_locations(1, 1)
      file = loc.path
      line ||= loc.lineno + 1
    end
    RubyVM::InstructionSequence.new("proc {|_|_.class_eval {#{src}}}",
                                    file, (path || file), line,
                                    tailcall_optimization: tailcall,
                                    trace_instruction: false)
      .eval[klass]
  end

  def tailcall(*args)
    self.class.tailcall(singleton_class, *args)
  end

  def test_tailcall
    bug4082 = '[ruby-core:33289]'

    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def fact_helper(n, res)
        if n == 1
          res
        else
          fact_helper(n - 1, n * res)
        end
      end
      def fact(n)
        fact_helper(n, 1)
      end
    end;
    assert_equal(9131, fact(3000).to_s.size, message(bug4082) {disasm(:fact_helper)})
  end

  def test_tailcall_with_block
    bug6901 = '[ruby-dev:46065]'

    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def identity(val)
        val
      end

      def delay
        -> {
          identity(yield)
        }
      end
    end;
    assert_equal(123, delay { 123 }.call, message(bug6901) {disasm(:delay)})
  end

  def just_yield
    yield
  end

  def test_tailcall_inhibited_by_block
    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def yield_result
        just_yield {:ok}
      end
    end;
    assert_equal(:ok, yield_result, message {disasm(:yield_result)})
  end

  def do_raise
    raise "should be rescued"
  end

  def errinfo
    $!
  end

  def test_tailcall_inhibited_by_rescue
    bug12082 = '[ruby-core:73871] [Bug #12082]'

    EnvUtil.suppress_warning {tailcall("#{<<-"begin;"}\n#{<<~"end;"}")}
    begin;
      def to_be_rescued
        return do_raise
        1 + 2
      rescue
        errinfo
      end
    end;
    result = assert_nothing_raised(RuntimeError, message(bug12082) {disasm(:to_be_rescued)}) {
      to_be_rescued
    }
    assert_instance_of(RuntimeError, result, bug12082)
    assert_equal("should be rescued", result.message, bug12082)
  end

  def test_tailcall_symbol_block_arg
    bug12565 = '[ruby-core:46065]'
    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def apply_one_and_two(&block)
        yield(1, 2)
      end

      def add_one_and_two
        apply_one_and_two(&:+)
      end
    end;
    assert_equal(3, add_one_and_two,
                 message(bug12565) {disasm(:add_one_and_two)})
  end

  def test_c_func_with_sp_offset_under_tailcall
    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def calc_one_plus_two
        1 + 2.abs
      end

      def one_plus_two
        calc_one_plus_two
      end
    end;
    assert_equal(3, one_plus_two)
  end

  def test_tailcall_and_post_arg
    tailcall(<<~RUBY)
      def ret_const = :ok

      def post_arg(_a = 1, _b) = ret_const
    RUBY

    # YJIT probably uses a fallback on the call to post_arg
    assert_equal(:ok, post_arg(0))
  end

  def test_tailcall_into_forwarding_method
    tailcall(<<~RUBY)
      def forwarded_to(*args, **kw) = [args, kw]

      def forwarding(...) = forwarded_to(...)

      def call_forwarding(a, b) = forwarding(a, b, k: 3)
    RUBY

    assert_equal([[100, 1], {k: 3}], call_forwarding(100, 1))
  end

  def test_tailcall_not_inherited_by_forwarded_call
    a = Class.new do
      def m(*args) = yield(*args)
    end

    b = Class.new(a) do
      def m(...)
        l1 = l2 = l3 = l4 = l5 = l6 = l7 = l8 = 1
        super { [l1, l2, l3, l4, l5, l6, l7, l8] }
      end
    end

    tailcall(<<~RUBY)
      def call(b) = b.m
    RUBY

    assert_equal([1, 1, 1, 1, 1, 1, 1, 1], call(b.new))
  end

  def test_tailcall_super
    parent = Class.new { def m(*args, **kw) = [args, kw] }
    zsuper = Class.new(parent)
    self.class.tailcall(zsuper, "def m(a, b) = super")
    forwarding = Class.new(parent)
    self.class.tailcall(forwarding, "def m(...) = super(...)")

    assert_equal([[1, 2], {}], zsuper.new.m(1, 2))
    assert_equal([[1, 2], {k: 3}], forwarding.new.m(1, 2, k: 3))
  end

  def test_tailcall_interrupted_by_sigint
    bug12576 = 'ruby-core:76327'
    script = "#{<<-"begin;"}\n#{<<~'end;'}"
    begin;
      RubyVM::InstructionSequence.compile_option = {
        :tailcall_optimization => true,
        :trace_instruction => false
      }

      eval "#{<<~"begin;"}\n#{<<~'end;1'}"
      begin;
        def foo
          foo
        end
        puts("start")
        STDOUT.flush
        foo
      end;1
    end;
    status, _err = EnvUtil.invoke_ruby([], "", true, true, **{}) {
      |in_p, out_p, err_p, pid|
      in_p.write(script)
      in_p.close
      out_p.gets
      sig = :INT
      begin
        Process.kill(sig, pid)
        Timeout.timeout(1) do
          *, stat = Process.wait2(pid)
          [stat, err_p.read]
        end
      rescue Timeout::Error
        if sig == :INT
          sig = :KILL
          retry
        else
          raise
        end
      end
    }
    assert_not_equal("SEGV", Signal.signame(status.termsig || 0), bug12576)
  end unless /mswin|mingw/ =~ RUBY_PLATFORM

  def test_tailcall_condition_block
    bug = '[ruby-core:78015] [Bug #12905]'

    src = "#{<<-"begin;"}\n#{<<~"end;"}", __FILE__, nil, __LINE__+1
    begin;
      def run(current, final)
        if current < final
          run(current+1, final)
        else
          nil
        end
      end
    end;

    obj = Object.new
    self.class.tailcall(obj.singleton_class, *src, tailcall: false)
    e = assert_raise(SystemStackError) {
      obj.run(1, Float::INFINITY)
    }
    level = e.backtrace_locations.size
    obj = Object.new
    self.class.tailcall(obj.singleton_class, *src, tailcall: true)
    level *= 2
    mesg = message {"#{bug}: #{$!.backtrace_locations.size} / #{level} stack levels"}
    assert_nothing_raised(SystemStackError, mesg) {
      obj.run(1, level)
    }
  end

  def test_tailcall_not_to_grow_stack
    bug16161 = '[ruby-core:94881]'

    tailcall("#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      def foo(n)
        return :ok if n < 1
        foo(n - 1)
      end
    end;
    assert_nothing_raised(SystemStackError, bug16161) do
      assert_equal(:ok, foo(1_000_000), bug16161)
    end
  end

  class Bug10557
    def [](_, &)
      block_given?
    end

    def []=(_, _, &)
      block_given?
    end
  end

  def test_block_given_aset_aref
    bug10557 = '[ruby-core:66595]'
    assert_equal(true, Bug10557.new.[](nil){}, bug10557)
    assert_equal(true, Bug10557.new.[](0){}, bug10557)
    assert_equal(true, Bug10557.new.[](false){}, bug10557)
    assert_equal(true, Bug10557.new.[](''){}, bug10557)
    assert_equal(true, Bug10557.new.[]=(nil, 1){}, bug10557)
    assert_equal(true, Bug10557.new.[]=(0, 1){}, bug10557)
    assert_equal(true, Bug10557.new.[]=(false, 1){}, bug10557)
    assert_equal(true, Bug10557.new.[]=('', 1){}, bug10557)
  end

  def test_string_freeze_block
    assert_separately([], "#{<<-"begin;"}\n#{<<~"end;"}")
    begin;
      class String
        undef freeze
        def freeze(&)
          block_given?
        end
      end
      assert_equal(true, "block".freeze {})
      assert_equal(false, "block".freeze)
    end;
  end

  def test_opt_case_dispatch
    code = "#{<<-"begin;"}\n#{<<~"end;"}"
    begin;
      case foo
      when "foo" then :foo
      when "f" "old" then :fold
      when true then true
      when false then false
      when :sym then :sym
      when 6 then :fix
      when nil then nil
      when 0.1 then :float
      when 0xffffffffffffffff then :big
      else
        :nomatch
      end
    end;
    check = {
      'foo' => :foo,
      'fold' => :fold,
      true => true,
      false => false,
      :sym => :sym,
      6 => :fix,
      nil => nil,
      0.1 => :float,
      0xffffffffffffffff => :big,
    }
    iseq = RubyVM::InstructionSequence.compile(code)
    assert_match %r{\bopt_case_dispatch\b}, iseq.disasm
    check.each do |foo, expect|
      assert_equal expect, eval("foo = #{foo.inspect}\n#{code}")
    end
    assert_equal :nomatch, eval("foo = :blah\n#{code}")
    check.each do |foo, _|
      klass = foo.class.to_s
      assert_separately([], "#{<<~"begin;"}\n#{<<~"end;"}")
      begin;
        class #{klass}
          undef ===
          def ===(*args)
            false
          end
        end
        foo = #{foo.inspect}
        ret = #{code}
        assert_equal :nomatch, ret, foo.inspect
      end;
    end
  end

  def test_eqq
    [ nil, true, false, 0.1, :sym, 'str', 0xffffffffffffffff ].each do |v|
      k = v.class.to_s
      assert_redefine_method(k, '===', "assert_equal(#{v.inspect} === 0, 0)")
      assert_performance_warning(k, '===')
    end
  end

  def test_opt_case_dispatch_inf
    inf = 1.0/0.0
    result = case inf
             when 1 then 1
             when 0 then 0
             else
               inf.to_i rescue nil
             end
    assert_nil result, '[ruby-dev:49423] [Bug #11804]'
  end

  def test_nil_safe_conditional_assign
    bug11816 = '[ruby-core:74993] [Bug #11816]'
    assert_ruby_status([], 'nil&.foo &&= false', bug11816)
  end

  def test_peephole_string_literal_range
    code = "#{<<~"begin;"}\n#{<<~"end;"}"
    begin;
      case ver
      when "2.0.0".."2.3.2" then :foo
      when "1.8.0"..."1.8.8" then :bar
      end
    end;
    [ true, false ].each do |opt|
      iseq = RubyVM::InstructionSequence.compile(code,
                                                 frozen_string_literal: opt)
      insn = iseq.disasm
      assert_match %r{putobject\s+#{Regexp.quote('"1.8.0"..."1.8.8"')}}, insn
      assert_match %r{putobject\s+#{Regexp.quote('"2.0.0".."2.3.2"')}}, insn
      assert_no_match(/dupstring/, insn)
      assert_no_match(/newrange/, insn)
    end
  end

  def test_peephole_dstr
    code = "#{<<~'begin;'}\n#{<<~'end;'}"
    begin;
      exp = -'a'
      z = 'a'
      [exp, -"#{z}"]
    end;
    [ false, true ].each do |fsl|
      iseq = RubyVM::InstructionSequence.compile(code,
                                                 frozen_string_literal: fsl)
      assert_same(*iseq.eval,
                  "[ruby-core:85542] [Bug #14475] fsl: #{fsl}")
    end
  end

  def test_peephole_array_freeze
    code = "#{<<~'begin;'}\n#{<<~'end;'}"
    begin;
      [1].freeze
    end;
    iseq = RubyVM::InstructionSequence.compile(code)
    insn = iseq.disasm
    assert_match(/opt_ary_freeze/, insn)
    assert_no_match(/duparray/, insn)
    assert_no_match(/send/, insn)
    assert_predicate([1].freeze, :frozen?)
    assert_in_out_err([], <<~RUBY, [":ok"])
      class Array
        prepend Module.new {
          def freeze
            :ok
          end
        }
      end
      p [1].freeze
    RUBY
  end

  def test_peephole_array_freeze_empty
    code = "#{<<~'begin;'}\n#{<<~'end;'}"
    begin;
      [].freeze
    end;
    iseq = RubyVM::InstructionSequence.compile(code)
    insn = iseq.disasm
    assert_match(/opt_ary_freeze/, insn)
    assert_no_match(/duparray/, insn)
    assert_no_match(/send/, insn)
    assert_predicate([].freeze, :frozen?)
    assert_in_out_err([], <<~RUBY, [":ok"])
      class Array
        prepend Module.new {
          def freeze
            :ok
          end
        }
      end
      p [].freeze
    RUBY
  end

  def test_peephole_hash_freeze
    code = "#{<<~'begin;'}\n#{<<~'end;'}"
    begin;
      {a:1}.freeze
    end;
    iseq = RubyVM::InstructionSequence.compile(code)
    insn = iseq.disasm
    assert_match(/opt_hash_freeze/, insn)
    assert_no_match(/duphash/, insn)
    assert_no_match(/send/, insn)
    assert_predicate([1].freeze, :frozen?)
    assert_in_out_err([], <<~RUBY, [":ok"])
      class Hash
        prepend Module.new {
          def freeze
            :ok
          end
        }
      end
      p({a:1}.freeze)
    RUBY
  end

  def test_peephole_hash_freeze_empty
    code = "#{<<~'begin;'}\n#{<<~'end;'}"
    begin;
      {}.freeze
    end;
    iseq = RubyVM::InstructionSequence.compile(code)
    insn = iseq.disasm
    assert_match(/opt_hash_freeze/, insn)
    assert_no_match(/duphash/, insn)
    assert_no_match(/send/, insn)
    assert_predicate([].freeze, :frozen?)
    assert_in_out_err([], <<~RUBY, [":ok"])
      class Hash
        prepend Module.new {
          def freeze
            :ok
          end
        }
      end
      p({}.freeze)
    RUBY
  end

  def test_peephole_static_swap
    code = <<~'RUBY'
      outer = nil
      m = Module.new
      outer::M = m
    RUBY
    iseq = RubyVM::InstructionSequence.compile(code)
    insn = iseq.disasm
    assert_no_match(/ getlocal\s/, insn, '[Bug #22377]') # unoptimized getlocal
  end

  def test_branch_condition_backquote
    bug = '[ruby-core:80740] [Bug #13444] redefined backquote should be called'
    class << self
      def `(s)
        @q = s
        @r
      end
    end

    @q = nil
    @r = nil
    assert_equal("bar", ("bar" unless `foo`), bug)
    assert_equal("foo", @q, bug)

    @q = nil
    @r = true
    assert_equal("bar", ("bar" if `foo`), bug)
    assert_equal("foo", @q, bug)

    @q = nil
    @r = "z"
    assert_equal("bar", ("bar" if `foo#{@r}`))
    assert_equal("fooz", @q, bug)
  end

  def test_branch_condition_def
    bug = '[ruby-core:80740] [Bug #13444] method should be defined'
    c = Class.new do
      raise "bug" unless def t;:ok;end
    end
    assert_nothing_raised(NoMethodError, bug) do
      assert_equal(:ok, c.new.t)
    end
  end

  def test_branch_condition_defs
    bug = '[ruby-core:80740] [Bug #13444] singleton method should be defined'
    raise "bug" unless def self.t;:ok;end
    assert_nothing_raised(NameError, bug) do
      assert_equal(:ok, t)
    end
  end

  def test_retry_label_in_unreachable_chunk
    bug = '[ruby-core:81272] [Bug #13578]'
    assert_valid_syntax("#{<<-"begin;"}\n#{<<-"end;"}", bug)
    begin;
      def t; if false; case 42; when s {}; end; end; end
    end;
  end

  def bptest_yield &b
    yield
  end

  def bptest_yield_pass &b
    bptest_yield(&b)
  end

  def bptest_bp_value &b
    b
  end

  def bptest_bp_pass_bp_value &b
    bptest_bp_value(&b)
  end

  def bptest_binding &b
    binding
  end

  def bptest_set &b
    b = Proc.new{2}
  end

  def test_block_parameter
    assert_equal(1, bptest_yield{1})
    assert_equal(1, bptest_yield_pass{1})
    assert_equal(1, send(:bptest_yield){1})

    assert_equal(Proc, bptest_bp_value{}.class)
    assert_equal nil, bptest_bp_value
    assert_equal(Proc, bptest_bp_pass_bp_value{}.class)
    assert_equal nil, bptest_bp_pass_bp_value

    assert_equal Proc, bptest_binding{}.local_variable_get(:b).class

    assert_equal 2, bptest_set{1}.call
  end

  def test_block_parameter_should_not_create_objects
    assert_separately [], <<-END
      def foo &b
      end
      h1 = {}; h2 = {}
      ObjectSpace.count_objects(h1) # rehearsal
      GC.start; GC.disable          # to disable GC while foo{}
      ObjectSpace.count_objects(h1)
      foo{}
      ObjectSpace.count_objects(h2)

      assert_equal 0, h2[:T_DATA] - h1[:T_DATA] # Proc is T_DATA
    END
  end

  def bptest_call(&b) = b.call(1, 2)
  def bptest_aref(&b) = b[1, 2]
  def bptest_dot_yield(&b) = b.yield(1, 2)
  def bptest_eqq(&b) = b === 2

  def test_symbol_to_proc
    assert_equal ["1"], [1].map(&:to_s)
    assert_performance_warning('Symbol', 'to_proc')
  end

  def test_symbol_to_proc_redefined
    {
      "def" => "class Symbol; def to_proc = proc { :redefined }; end",
      "prepend" => "Symbol.prepend(Module.new { def to_proc = proc { :redefined } })",
      "prepend then def" => "m = Module.new; Symbol.prepend(m); m.define_method(:to_proc) { proc { :redefined } }",
      "alias" => "class Symbol; def other = proc { :redefined }; alias to_proc other; end",
      "refine then def" => "Module.new { refine(Symbol) { def to_proc = super } }; class Symbol; def to_proc = proc { :redefined }; end",
      "refine then prepend" => "Module.new { refine(Symbol) { def to_proc = super } }; Symbol.prepend(Module.new { def to_proc = proc { :redefined } })",
      "prepend, refine, then def" => "Symbol.prepend(Module.new); Module.new { refine(Symbol) { def to_proc = super } }; class Symbol; def to_proc = proc { :redefined }; end",
      "private then def" => "Symbol.send(:private, :to_proc); class Symbol; def to_proc = proc { :redefined }; end",
    }.each do |name, redefine|
      assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
        $VERBOSE = nil
        redefine, name = #{redefine.dump}, #{name.dump}
        begin;
          def pass = [1].map(&:to_s)
          assert_equal ["1"], pass
          eval(redefine, TOPLEVEL_BINDING)
          assert_equal [:redefined], pass, name
        end;
    end
  end

  def test_symbol_to_proc_removed
    %w[undef_method remove_method].each do |remove|
      assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
        remove = :#{remove}
        begin;
          def pass = [1].map(&:to_s)
          assert_equal ["1"], pass
          Symbol.send(remove, :to_proc)
          assert_raise(TypeError, remove.to_s) { pass }
        end;
    end
  end

  # These set the redefinition flag but leave the builtin Symbol#to_proc in
  # place, so refinements at the call site must still apply to the symbol.
  def test_symbol_to_proc_flagged_but_builtin
    refine = "Module.new { refine(Symbol) { def to_proc = proc { :redefined } } }"
    {
      "refine" => refine,
      "refine then prepend" => "#{refine}; Symbol.prepend(Module.new)",
      "prepend then refine" => "Symbol.prepend(Module.new); #{refine}",
      "private" => "Symbol.send(:private, :to_proc)",
      "refine then private" => "#{refine}; Symbol.send(:private, :to_proc)",
    }.each do |name, change|
      assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
        change, name = #{change.dump}, #{name.dump}
        begin;
          # Defined before `using`, so only the block can carry the refinement.
          def yield_one = yield(1)
          using Module.new { refine(Integer) { def refined_only = :refined } }
          def pass = yield_one(&:refined_only)
          assert_equal :refined, pass
          eval(change, TOPLEVEL_BINDING)
          assert_equal :refined, pass, name
        end;
    end
  end

  def test_block_param_proxy_aref_yield_and_eqq
    %i[bptest_call bptest_aref bptest_dot_yield bptest_eqq].each do |name|
      assert_include(RubyVM::InstructionSequence.of(method(name)).disasm,
                     "getblockparamproxy", "#{name} should use the block param proxy")
    end
    assert_equal(3, bptest_call {|a, b| a + b})
    assert_equal(3, bptest_aref {|a, b| a + b})
    assert_equal(3, bptest_dot_yield {|a, b| a + b})
    assert_equal(3, bptest_eqq {|a| a + 1})
  end

  def test_block_param_proxy_should_not_create_objects
    assert_separately [], <<-END
      def viacall(&b) = b.call
      def viaaref(&b) = b[]
      def viayield(&b) = b.yield
      def viaeqq(&b) = b === 1
      viacall{}; viaaref{}; viayield{}; viaeqq{} # warm up caches
      h1 = {}; h2 = {}
      ObjectSpace.count_objects(h1)
      GC.start; GC.disable
      ObjectSpace.count_objects(h1)
      1000.times { viacall{}; viaaref{}; viayield{}; viaeqq{} }
      ObjectSpace.count_objects(h2)

      # The proxy avoids materializing a Proc (T_DATA), so allocations must
      # not scale with the number of calls.
      assert_operator(h2[:T_DATA] - h1[:T_DATA], :<, 1000)
    END
  end

  def test_block_param_proxy_honors_redefinition
    assert_separately [], <<-END
      $VERBOSE = nil # silence "method redefined" warnings
      def viacall(&b) = b.call
      def viaaref(&b) = b[]
      def viayield(&b) = b.yield
      def viaeqq(&b) = b === 1

      assert_equal(:orig, viacall { :orig })
      assert_equal(:orig, viaaref { :orig })
      assert_equal(:orig, viayield { :orig })
      assert_equal(:orig, viaeqq { :orig })

      class Proc
        def [](*) = :redef_aref
      end
      assert_equal(:redef_aref, viaaref { :orig }, "redefining Proc#[] must deopt blk[]")
      assert_equal(:orig, viacall { :orig }, "Proc#[] redefinition must not affect blk.call")
      assert_equal(:orig, viayield { :orig }, "Proc#[] redefinition must not affect blk.yield")
      assert_equal(:orig, viaeqq { :orig }, "Proc#[] redefinition must not affect blk === x")

      class Proc
        def yield(*) = :redef_yield
      end
      assert_equal(:redef_yield, viayield { :orig }, "redefining Proc#yield must deopt blk.yield")
      assert_equal(:orig, viacall { :orig }, "Proc#yield redefinition must not affect blk.call")

      class Proc
        def ===(*) = :redef_eqq
      end
      assert_equal(:redef_eqq, viaeqq { :orig }, "redefining Proc#=== must deopt blk === x")
      assert_equal(:orig, viacall { :orig }, "Proc#=== redefinition must not affect blk.call")

      class Proc
        def call(*) = :redef_call
      end
      assert_equal(:redef_call, viacall { :orig }, "redefining Proc#call must deopt blk.call")
    END
  end

  def test_peephole_optimization_without_trace
    assert_ruby_status [], <<-END
      RubyVM::InstructionSequence.compile_option = {trace_instruction: false}
      eval "def foo; 1.times{|(a), &b| nil && a}; end"
    END
  end

  def test_clear_unreachable_keyword_args
    assert_ruby_status [], <<-END, timeout: 60
      script =  <<-EOS
        if true
        else
          foo(k1:1)
        end
      EOS
      GC.stress = true
      30.times{
        RubyVM::InstructionSequence.compile(script)
      }
    END
  end

  def test_callinfo_unreachable_path
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      iseq = RubyVM::InstructionSequence.compile("if false; foo(bar: :baz); else :ok end")
      bin = iseq.to_binary
      iseq = RubyVM::InstructionSequence.load_from_binary(bin)
      assert_instance_of(RubyVM::InstructionSequence, iseq)
      assert_equal(:ok, iseq.eval)
    end;
  end

  def test_side_effect_in_popped_splat
    bug = '[ruby-core:84340] [Bug #14201]'
    eval("{**(bug = nil; {})};42")
    assert_nil(bug)

    bug = '[ruby-core:85486] [Bug #14459]'
    h = {}
    assert_equal(bug, eval('{ok: 42, **h}; bug'))
    assert_equal(:ok, eval('{ok: bug = :ok, **h}; bug'))
    assert_empty(h)
  end

  def test_overwritten_blockparam
    obj = Object.new
    def obj.a(&block)
      block = 1
      return :ok if block
      :ng
    end
    assert_equal(:ok, obj.a())
  end

  def test_blockparam_in_rescue
    obj = Object.new
    def obj.foo(&b)
      raise
    rescue
      b.call
    end
    result = nil
    assert_equal(42, obj.foo {result = 42})
    assert_equal(42, result)
  end

  def test_unconditional_branch_to_leave_block
    assert_valid_syntax("#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      tap {true || tap {}}
    end;
  end

  def test_jump_elimination_with_optimized_out_block
    x = Object.new
    def x.bug(obj)
      if obj || obj
        obj = obj
      else
        raise "[ruby-core:87830] [Bug #14897]"
      end
      obj
    end
    assert_equal(:ok, x.bug(:ok))
  end

  def test_jump_elimination_with_optimized_out_block_2
    x = Object.new
    def x.bug
      a = "aaa"
      ok = :NG
      if a == "bbb" || a == "ccc" then
        a = a
      else
        ok = :ok
      end
      ok
    end
    assert_equal(:ok, x.bug)
  end

  def test_peephole_branch_dup_with_label_after_dup
    assert_ruby_status [], <<-END
      src = <<~'SRC'
        $g&.call&.to_s
        [*d, [__dir__].each(&:each), C1.value(/ab/o, &b)].each {}
        begin
          ((-243 != qux) ? (1..2) : 8i&.value) => ^([1].select(&:to_s))
        rescue
          ((-243 != qux) ? (1..2) : 8i&.value) => ^([1].select(&:to_s))
        end
      SRC
      RubyVM::InstructionSequence.compile(src)
    END
  end

  def test_peephole_jump_after_newarray
    i = 0
    %w(1) || 2 while (i += 1) < 100
    assert_equal(100, i)
  end

  def test_optimized_empty_ensure
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}", timeout: 10)
    begin;
      assert_raise(RuntimeError) {
        begin raise ensure nil if nil end
      }
    end;
  end

  def test_optimized_rescue
    assert_in_out_err("", "#{<<~"begin;"}\n#{<<~'end;'}", [], /END \(RuntimeError\)/)
    begin;
      if false
        begin
          require "some_mad_stuff"
        rescue LoadError
          puts "no mad stuff loaded"
        end
      end

      raise  "END"
    end;
  end

  class Objtostring
  end

  def test_objtostring_immediate
    assert_raise(NoMethodError){"#{BasicObject.new}"}
    assert_redefine_method('Symbol', 'to_s', <<-'end')
      assert_match %r{\A#<Symbol:0x[0-9a-f]+>\z}, "#{:foo}"
    end
    assert_redefine_method('NilClass', 'to_s', <<-'end')
      assert_match %r{\A#<NilClass:0x[0-9a-f]+>\z}, "#{nil}"
    end
    assert_redefine_method('TrueClass', 'to_s', <<-'end')
      assert_match %r{\A#<TrueClass:0x[0-9a-f]+>\z}, "#{true}"
    end
    assert_redefine_method('FalseClass', 'to_s', <<-'end')
      assert_match %r{\A#<FalseClass:0x[0-9a-f]+>\z}, "#{false}"
    end
  end

  def test_objtostring_fixnum
    assert_redefine_method('Integer', 'to_s', <<-'end')
      (-1..10).each { |i|
        assert_match %r{\A#<Integer:0x[0-9a-f]+>\z}, "#{i}"
      }
    end
  end

  def test_objtostring
    assert_equal "TestRubyOptimization::Objtostring", "#{Objtostring}"
    assert_match %r{\A#<Class:0x[0-9a-f]+>\z}, "#{Class.new}"
    assert_match %r{\A#<Module:0x[0-9a-f]+>\z}, "#{Module.new}"
    o = Object.new
    def o.to_s; 1; end
    assert_match %r{\A#<Object:0x[0-9a-f]+>\z}, "#{o}"
  end

  def test_opt_duparray_send_include_p
    [
      'x = :b; [:a, :b].include?(x)',
      '@c = :b; [:a, :b].include?(@c)',
      '@c = "b"; %i[a b].include?(@c.to_sym)',
      '[:a, :b].include?(self) == false',
      "[:a, :b].include?(:a)",
      "[true, false].include?(false)",
      "[1, nil].include?(nil)",
      "# frozen_string_literal: true\n['a', 'b'].include?('a')",
      "# frozen_string_literal: true\n['a', 'b'].include?('c') == false",
      "# frozen_string_literal: true\n['a', 'b'].include?(2) == false",
      "# frozen_string_literal: true\n['a', 'b'].include?(/a/) == false",
    ].each do |code|
      iseq = RubyVM::InstructionSequence.compile(code)
      insn = iseq.disasm
      assert_match(/opt_duparray_send/, insn)
      assert_no_match(/\bduparray\b/, insn)
      assert_equal(true, eval(code))
    end

    x, y = :b, :c
    assert_equal(true,  [:a, :b].include?(x))
    assert_equal(false, [:a, :b].include?(y))

    assert_in_out_err([], <<~RUBY, ["1,2", "3,3", "1,2", "4,4"])
      class Array
        prepend(Module.new do
          def include?(i)
            puts self.join(",")
            # Modify self to prove that we are operating on a copy.
            map! { i }
            puts self.join(",")
          end
        end)
      end
      def x(i)
        [1, 2].include?(i)
      end
      x(3)
      x(4)
    RUBY

    # Ensure raises happen correctly.
    assert_in_out_err([], <<~RUBY, ["will raise", "int 1 not 3"])
      class Integer
        undef_method :==
        def == x
          raise "int \#{self} not \#{x}"
        end
      end
      x = 3
      puts "will raise"
      begin
        p [1, 2].include?(x)
      rescue
        puts $!
      end
    RUBY
  end

  def test_opt_newarray_send_include_p
    [
      'b = :b; [:a, b].include?(:b)',
      # Use Object.new to ensure that we get newarray rather than duparray.
      'value = 1; [Object.new, true, "true", 1].include?(value)',
      'value = 1; [Object.new, "1"].include?(value.to_s)',
      '[Object.new, "1"].include?(self) == false',
    ].each do |code|
      iseq = RubyVM::InstructionSequence.compile(code)
      insn = iseq.disasm
      assert_match(/opt_newarray_send/, insn)
      assert_no_match(/\bnewarray\b/, insn)
      assert_equal(true, eval(code))
    end

    x, y = :b, :c
    assert_equal(true,  [:a, x].include?(x))
    assert_equal(false, [:a, x].include?(y))

    assert_in_out_err([], <<~RUBY, ["1,3", "3,3", "1,4", "4,4"])
      class Array
        prepend(Module.new do
          def include?(i)
            puts self.join(",")
            # Modify self to prove that we are operating on a copy.
            map! { i }
            puts self.join(",")
          end
        end)
      end
      def x(i)
        [1, i].include?(i)
      end
      x(3)
      x(4)
    RUBY

    # Ensure raises happen correctly.
    assert_in_out_err([], <<~RUBY, ["will raise", "int 1 not 3"])
      class Integer
        undef_method :==
        def == x
          raise "int \#{self} not \#{x}"
        end
      end
      x = 3
      puts "will raise"
      begin
        p [1, x].include?(x)
      rescue
        puts $!
      end
    RUBY
  end

  def test_opt_new_string_initialize
    assert_in_out_err([], <<~RUBY, ["OK"])
      $VERBOSE = false
      class String
        def initialize foo:
          super()
          self << foo
        end
      end

      puts String.new(foo: "OK")
    RUBY
  end

  def test_opt_new_hash_initialize
    assert_in_out_err([], <<~RUBY, ["OK"])
      $VERBOSE = false
      class Hash
        def initialize
          super()
          self[:redefined] = "OK"
        end
      end

      puts Hash.new[:redefined]
    RUBY
  end

  def test_opt_new_with_safe_navigation
    payload = nil
    assert_nil payload&.new
  end

  def test_opt_new
    pos_initialize = "
      def initialize a, b
        @a = a
        @b = b
      end
    "
    kw_initialize = "
      def initialize a:, b:
        @a = a
        @b = b
      end
    "
    kw_hash_initialize = "
      def initialize a, **kw
        @a = a
        @b = kw[:b]
      end
    "
    pos_prelude = "class OptNewFoo; #{pos_initialize}; end;"
    kw_prelude = "class OptNewFoo; #{kw_initialize}; end;"
    kw_hash_prelude = "class OptNewFoo; #{kw_hash_initialize}; end;"
    [
      "#{pos_prelude} OptNewFoo.new 1, 2",
      "#{pos_prelude} a = 1; b = 2; OptNewFoo.new a, b",
      "#{pos_prelude} def optnew_foo(a, b) = OptNewFoo.new(a, b); optnew_foo 1, 2",
      "#{pos_prelude} def optnew_foo(*a) = OptNewFoo.new(*a); optnew_foo 1, 2",
      "#{pos_prelude} def optnew_foo(...) = OptNewFoo.new(...); optnew_foo 1, 2",
      "#{kw_prelude} def optnew_foo(**a) = OptNewFoo.new(**a); optnew_foo a: 1, b: 2",
      "#{kw_hash_prelude} def optnew_foo(*a, **b) = OptNewFoo.new(*a, **b); optnew_foo 1, b: 2",
    ].each do |code|
      iseq = RubyVM::InstructionSequence.compile(code)
      insn = iseq.disasm
      assert_match(/opt_new/, insn)
      assert_match(/OptNewFoo:.+@a=1, @b=2/, iseq.eval.inspect)
      # clean up to avoid warnings
      Object.send :remove_const, :OptNewFoo
      Object.remove_method :optnew_foo if defined?(optnew_foo)
    end
    [
      'def optnew_foo(&) = OptNewFoo.new(&)',
      'def optnew_foo(a, ...) = OptNewFoo.new(a, ...)',
    ].each do |code|
      iseq = RubyVM::InstructionSequence.compile(code)
      insn = iseq.disasm
      assert_no_match(/opt_new/, insn)
    end
  end

  class SimpleObj
    attr_reader :called_method

    def initialize
      @called_method = :original
    end
  end

  module SimpleObjRefinement
    refine SimpleObj do
      def initialize
        @called_method = :refined
      end
    end
  end

  module RefineInitialize
    using SimpleObjRefinement

    def self.call_new
      SimpleObj.new
    end

    def self.call_allocate_send_initialize
      obj = SimpleObj.allocate
      obj.send(:initialize)
      obj
    end
  end

  class ReverseSimpleObj
    attr_reader :called_method

    def initialize
      @called_method = :original
    end
  end

  module ReverseSimpleObjRefinement
    refine ReverseSimpleObj do
      def initialize
        @called_method = :refined
      end
    end
  end

  module ReverseRefineInitialize
    using ReverseSimpleObjRefinement

    def self.call_new
      ReverseSimpleObj.new
    end

    def self.call_allocate_send_initialize
      obj = ReverseSimpleObj.allocate
      obj.send(:initialize)
      obj
    end
  end

  def test_opt_new_with_refinement
    assert_equal :original, SimpleObj.new.called_method
    assert_equal :original, RefineInitialize.call_new.called_method
    assert_equal :refined, RefineInitialize.call_allocate_send_initialize.called_method

    # Same test in reverse to ensure neither call cache can be poisoned
    assert_equal :refined, ReverseRefineInitialize.call_allocate_send_initialize.called_method
    assert_equal :original, ReverseSimpleObj.new.called_method
    assert_equal :original, ReverseRefineInitialize.call_new.called_method
  end
end
