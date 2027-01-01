# frozen_string_literal: true
#
# This set of tests can be run with:
# make test-all TESTS='test/ruby/test_yjit.rb'

require 'test/unit'
require 'envutil'
require 'tmpdir'
require_relative '../lib/jit_support'

return unless JITSupport.yjit_supported?

require 'stringio'

# Tests for YJIT with assertions on compilation and side exits
# insipired by the RJIT tests in test/ruby/test_rjit.rb
class TestYJIT < Test::Unit::TestCase
  running_with_yjit = defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled?

  def test_yjit_in_ruby_description
    assert_include(RUBY_DESCRIPTION, '+YJIT')
  end if running_with_yjit

  # Check that YJIT is in the version string
  def test_yjit_in_version
    [
      %w(--version --yjit),
      %w(--version --disable-yjit --yjit),
      %w(--version --disable-yjit --enable-yjit),
      %w(--version --disable-yjit --enable=yjit),
      %w(--version --disable=yjit --yjit),
      %w(--version --disable=yjit --enable-yjit),
      %w(--version --disable=yjit --enable=yjit),
      %w(--version --jit),
      %w(--version --disable-jit --jit),
      %w(--version --disable-jit --enable-jit),
      %w(--version --disable-jit --enable=jit),
      %w(--version --disable=jit --yjit),
      %w(--version --disable=jit --enable-jit),
      %w(--version --disable=jit --enable=jit),
    ].each do |version_args|
      assert_in_out_err(version_args) do |stdout, stderr|
        assert_equal(RUBY_DESCRIPTION, stdout.first)
        assert_equal([], stderr)
      end
    end
  end if running_with_yjit

  def test_command_line_switches
    assert_in_out_err('--yjit-', '', [], /invalid option --yjit-/)
    assert_in_out_err('--yjithello', '', [], /invalid option --yjithello/)
    limit = /x64-mswin/ =~ RUBY_PLATFORM ? 3 : 5
    assert_in_out_err("--yjit-temp-regs=#{limit + 1}", '', [], /--yjit-temp-regs must be <= #{limit}\n.*invalid YJIT option 'temp-regs=#{limit + 1}'/m)
    #assert_in_out_err('--yjit-call-threshold', '', [], /--yjit-call-threshold needs an argument/)
    #assert_in_out_err('--yjit-call-threshold=', '', [], /--yjit-call-threshold needs an argument/)
  end

  def test_exec_mem_size_rejects_sizes_that_overflow_u32
    # 4095 MiB is the largest size whose byte count fits in u32.
    assert_in_out_err(%w[--yjit --yjit-exec-mem-size=4095 -e] + ['p RubyVM::YJIT.enabled?'], '', ['true'], [])
    assert_in_out_err(%w[--yjit-exec-mem-size=4096 -e] + [''], '', [], /invalid YJIT option 'exec-mem-size=4096'/)
  end

  def test_perf_map_on_windows
    warning = ['WARNING: --yjit-perf does not write a perf map on Windows']
    assert_in_out_err(%w[--yjit-perf --yjit-call-threshold=1], 'def foo = 1; foo; p :ok', [':ok'], warning, success: true)
    assert_in_out_err(%w[--yjit-perf=fp --yjit-call-threshold=1], 'def foo = 1; foo; p :ok', [':ok'], [], success: true)
  end if /mswin/ =~ RUBY_PLATFORM

  def test_rel32_calls_on_windows
    stats = assert_compiles(<<~'RUBY', exits: :any)
      def foo = [1, 2].sum
      foo
    RUBY
    if stats[:num_send_x86_rel32] == 0 && stats[:num_send_x86_reg] > 0
      omit "the JIT region was reserved out of rel32 range of the C functions"
    end
    assert_operator stats[:num_send_x86_rel32], :>, 0
  end if /x64-mswin/ =~ RUBY_PLATFORM

  def test_yjit_enable
    args = []
    args << "--disable=yjit" if RubyVM::YJIT.enabled?
    assert_separately(args, <<~'RUBY')
      refute_predicate RubyVM::YJIT, :enabled?
      refute_includes RUBY_DESCRIPTION, "+YJIT"

      RubyVM::YJIT.enable

      assert_predicate RubyVM::YJIT, :enabled?
      assert_include RUBY_DESCRIPTION, "+YJIT"
    RUBY
  end

  def test_yjit_disable
    assert_separately(["--yjit", "--yjit-disable"], <<~'RUBY')
      refute_predicate RubyVM::YJIT, :enabled?
      refute_includes RUBY_DESCRIPTION, "+YJIT"

      RubyVM::YJIT.enable

      assert_predicate RubyVM::YJIT, :enabled?
      assert_include RUBY_DESCRIPTION, "+YJIT"
    RUBY
  end

  def test_yjit_enable_stats_false
    assert_separately(["--yjit-disable", "--yjit-stats"], <<~RUBY, ignore_stderr: true)
      assert_false RubyVM::YJIT.enabled?
      assert_nil RubyVM::YJIT.runtime_stats

      RubyVM::YJIT.enable

      assert_true RubyVM::YJIT.enabled?
      assert_true RubyVM::YJIT.runtime_stats[:all_stats]
    RUBY
  end

  def test_yjit_enable_stats_true
    args = []
    args << "--disable=yjit" if RubyVM::YJIT.enabled?
    assert_separately(args, <<~RUBY, ignore_stderr: true)
      assert_false RubyVM::YJIT.enabled?
      assert_nil RubyVM::YJIT.runtime_stats

      RubyVM::YJIT.enable(stats: true)

      assert_true RubyVM::YJIT.enabled?
      assert_true RubyVM::YJIT.runtime_stats[:all_stats]
    RUBY
  end

  def test_yjit_enable_stats_quiet
    assert_in_out_err(['--yjit-disable', '-e', 'RubyVM::YJIT.enable(stats: true)']) do |_stdout, stderr, _status|
      assert_not_empty stderr
    end
    assert_in_out_err(['--yjit-disable', '-e', 'RubyVM::YJIT.enable(stats: :quiet)']) do |_stdout, stderr, _status|
      assert_empty stderr
    end
  end

  def test_yjit_enable_with_call_threshold
    assert_separately(%w[--yjit-disable --yjit-call-threshold=1], <<~RUBY)
      def not_compiled = nil
      def will_compile = nil
      def compiled_counts = RubyVM::YJIT.runtime_stats&.dig(:compiled_iseq_count)

      not_compiled
      assert_nil compiled_counts
      assert_false RubyVM::YJIT.enabled?

      RubyVM::YJIT.enable

      will_compile
      assert compiled_counts > 0
      assert_true RubyVM::YJIT.enabled?
    RUBY
  end

  def test_yjit_enable_with_monkey_patch
    assert_ruby_status(%w[--yjit-disable], <<~RUBY)
      # This lets rb_method_entry_at(rb_mKernel, ...) return NULL
      Kernel.prepend(Module.new)

      # This must not crash with "undefined optimized method!"
      RubyVM::YJIT.enable
    RUBY
  end

  def test_yjit_enable_with_valid_runtime_call_threshold_option
    assert_in_out_err(['--yjit-disable', '-e',
                       'RubyVM::YJIT.enable(call_threshold: 1); puts RubyVM::YJIT.enabled?']) do |stdout, stderr, _status|
      assert_empty stderr
      assert_include stdout.join, "true"
    end
  end

  def test_yjit_enable_with_invalid_runtime_call_threshold_option
    assert_in_out_err(['--yjit-disable', '-e', 'RubyVM::YJIT.enable(call_threshold: 0)']) do |stdout, stderr, status|
      assert_not_empty stderr
      assert_match(/ArgumentError/, stderr.join)
      assert_equal 1, status.exitstatus
    end
  end

  def test_yjit_enable_with_invalid_runtime_mem_size_option
    assert_in_out_err(['--yjit-disable', '-e', 'RubyVM::YJIT.enable(mem_size: 0)']) do |stdout, stderr, status|
      assert_not_empty stderr
      assert_match(/ArgumentError/, stderr.join)
      assert_equal 1, status.exitstatus
    end
  end

  if JITSupport.zjit_supported?
    def test_yjit_enable_with_zjit_enabled
      assert_in_out_err(['--zjit'], 'puts RubyVM::YJIT.enable', ['false'], ['Only one JIT can be enabled at the same time.'])
    end
  end

  def test_yjit_stats_and_v_no_error
    _stdout, stderr, _status = invoke_ruby(%w(-v --yjit-stats), '', true, true)
    refute_includes(stderr, "NoMethodError")
  end

  def test_enable_from_env_var
    yjit_child_env = {'RUBY_YJIT_ENABLE' => '1'}
    assert_in_out_err([yjit_child_env, '--version'], '') do |stdout, stderr|
      assert_equal(RUBY_DESCRIPTION, stdout.first)
      assert_equal([], stderr)
    end
    assert_in_out_err([yjit_child_env, '-e puts RUBY_DESCRIPTION'], '', [RUBY_DESCRIPTION])
    assert_in_out_err([yjit_child_env, '-e p RubyVM::YJIT.enabled?'], '', ['true'])
  end if running_with_yjit

  def test_compile_setclassvariable
    script = 'class Foo; def self.foo; @@foo = 1; end; end; Foo.foo'
    assert_compiles(script, insns: %i[setclassvariable], result: 1)
  end

  def test_compile_getclassvariable
    script = 'class Foo; @@foo = 1; def self.foo; @@foo; end; end; Foo.foo'
    assert_compiles(script, insns: %i[getclassvariable], result: 1)
  end

  def test_compile_putnil
    assert_compiles('nil', insns: %i[putnil], result: nil)
  end

  def test_compile_putobject
    assert_compiles('true', insns: %i[putobject], result: true)
    assert_compiles('123', insns: %i[putobject], result: 123)
    assert_compiles(':foo', insns: %i[putobject], result: :foo)
  end

  def test_compile_opt_succ
    assert_compiles('1.succ', insns: %i[opt_succ], result: 2)
  end

  def test_compile_opt_not
    assert_compiles('!false', insns: %i[opt_not], result: true)
    assert_compiles('!nil', insns: %i[opt_not], result: true)
    assert_compiles('!true', insns: %i[opt_not], result: false)
    assert_compiles('![]', insns: %i[opt_not], result: false)
  end

  def test_compile_opt_newarray
    assert_compiles('[]', insns: %i[newarray], result: [])
    assert_compiles('[1+1]', insns: %i[newarray opt_plus], result: [2])
    assert_compiles('[1,1+1,3,4,5,6]', insns: %i[newarray opt_plus], result: [1, 2, 3, 4, 5, 6])
  end

  def test_compile_opt_duparray
    assert_compiles('[1]', insns: %i[duparray], result: [1])
    assert_compiles('[1, 2, 3]', insns: %i[duparray], result: [1, 2, 3])
  end

  def test_compile_newrange
    assert_compiles('s = 1; (s..5)', insns: %i[newrange], result: 1..5)
    assert_compiles('s = 1; e = 5; (s..e)', insns: %i[newrange], result: 1..5)
    assert_compiles('s = 1; (s...5)', insns: %i[newrange], result: 1...5)
    assert_compiles('s = 1; (s..)', insns: %i[newrange], result: 1..)
    assert_compiles('e = 5; (..e)', insns: %i[newrange], result: ..5)
  end

  def test_compile_duphash
    assert_compiles('{ two: 2 }', insns: %i[duphash], result: { two: 2 })
  end

  def test_compile_newhash
    assert_compiles('{}', insns: %i[newhash], result: {})
    assert_compiles('{ two: 1 + 1 }', insns: %i[newhash], result: { two: 2 })
    assert_compiles('{ 1 + 1 => :two }', insns: %i[newhash], result: { 2 => :two })
  end

  def test_compile_opt_nil_p
    assert_compiles('nil.nil?', insns: %i[opt_nil_p], result: true)
    assert_compiles('false.nil?', insns: %i[opt_nil_p], result: false)
    assert_compiles('true.nil?', insns: %i[opt_nil_p], result: false)
    assert_compiles('(-"").nil?', insns: %i[opt_nil_p], result: false)
    assert_compiles('123.nil?', insns: %i[opt_nil_p], result: false)
  end

  def test_compile_eq_fixnum
    assert_compiles('123 == 123', insns: %i[opt_eq], result: true)
    assert_compiles('123 == 456', insns: %i[opt_eq], result: false)
  end

  def test_compile_eq_string
    assert_compiles('-"" == -""', insns: %i[opt_eq], result: true)
    assert_compiles('-"foo" == -"foo"', insns: %i[opt_eq], result: true)
    assert_compiles('-"foo" == -"bar"', insns: %i[opt_eq], result: false)
  end

  def test_compile_eq_symbol
    assert_compiles(':foo == :foo', insns: %i[opt_eq], result: true)
    assert_compiles(':foo == :bar', insns: %i[opt_eq], result: false)
    assert_compiles(':foo == "foo".to_sym', insns: %i[opt_eq], result: true)
  end

  def test_compile_eq_object
    assert_compiles(<<~RUBY, insns: %i[opt_eq], result: false)
      def eq(a, b)
        a == b
      end

      eq(Object.new, Object.new)
    RUBY

    assert_compiles(<<~RUBY, insns: %i[opt_eq], result: true)
      def eq(a, b)
        a == b
      end

      obj = Object.new
      eq(obj, obj)
    RUBY
  end

  def test_compile_eq_arbitrary_class
    assert_compiles(<<~RUBY, insns: %i[opt_eq], result: "yes")
      def eq(a, b)
        a == b
      end

      class Foo
        def ==(other)
          "yes"
        end
      end

      eq(Foo.new, Foo.new)
      eq(Foo.new, Foo.new)
    RUBY
  end

  def test_compile_opt_lt
    assert_compiles('1 < 2', insns: %i[opt_lt])
    assert_compiles('"a" < "b"', insns: %i[opt_lt])
  end

  def test_compile_opt_le
    assert_compiles('1 <= 2', insns: %i[opt_le])
    assert_compiles('"a" <= "b"', insns: %i[opt_le])
  end

  def test_compile_opt_gt
    assert_compiles('1 > 2', insns: %i[opt_gt])
    assert_compiles('"a" > "b"', insns: %i[opt_gt])
  end

  def test_compile_opt_ge
    assert_compiles('1 >= 2', insns: %i[opt_ge])
    assert_compiles('"a" >= "b"', insns: %i[opt_ge])
  end

  def test_compile_opt_plus
    assert_compiles('1 + 2', insns: %i[opt_plus])
    assert_compiles('"a" + "b"', insns: %i[opt_plus])
    assert_compiles('[:foo] + [:bar]', insns: %i[opt_plus])
  end

  def test_compile_opt_minus
    assert_compiles('1 - 2', insns: %i[opt_minus])
    assert_compiles('[:foo, :bar] - [:bar]', insns: %i[opt_minus])
  end

  def test_compile_opt_or
    assert_compiles('1 | 2', insns: %i[opt_or])
    assert_compiles('[:foo] | [:bar]', insns: %i[opt_or])
  end

  def test_compile_opt_and
    assert_compiles('1 & 2', insns: %i[opt_and])
    assert_compiles('[:foo, :bar] & [:bar]', insns: %i[opt_and])
  end

  def test_compile_set_and_get_global
    assert_compiles('$foo = 123; $foo', insns: %i[setglobal], result: 123)
  end

  def test_compile_putspecialobject
    assert_compiles('-> {}', insns: %i[putspecialobject])
  end

  def test_compile_tostring
    assert_no_exits('"i am a string #{true}"')
  end

  def test_compile_opt_aset
    assert_compiles('[1,2,3][2] = 4', insns: %i[opt_aset], frozen_string_literal: false)
    assert_compiles('{}[:foo] = :bar', insns: %i[opt_aset], frozen_string_literal: false)
    assert_compiles('[1,2,3][0..-1] = []', insns: %i[opt_aset], frozen_string_literal: false)
    assert_compiles('"foo"[3] = "d"', insns: %i[opt_aset], frozen_string_literal: false)
  end

  def test_compile_attr_set
    assert_no_exits(<<~EORB)
    class Foo
      attr_accessor :bar
    end

    foo = Foo.new
    foo.bar = 3
    foo.bar = 3
    foo.bar = 3
    foo.bar = 3
    EORB
  end

  def test_compile_regexp
    assert_no_exits('/#{true}/')
  end

  def test_compile_dynamic_symbol
    assert_compiles(':"#{"foo"}"', insns: %i[intern])
    assert_compiles('s = "bar"; :"foo#{s}"', insns: %i[intern])
  end

  def test_getlocal_with_level
    assert_compiles(<<~RUBY, insns: %i[getlocal opt_plus], result: [[7]])
      def foo(foo, bar)
        [1].map do |x|
          [1].map do |y|
            foo + bar
          end
        end
      end

      foo(5, 2)
    RUBY
  end

  def test_setlocal_with_level
    assert_no_exits(<<~RUBY)
      def sum(arr)
        sum = 0
        arr.each do |x|
          sum += x
        end
        sum
      end

      sum([1,2,3])
    RUBY
  end

  def test_string_then_nil
    assert_compiles(<<~RUBY, insns: %i[opt_nil_p], result: true)
      def foo(val)
        val.nil?
      end

      foo("foo")
      foo(nil)
    RUBY
  end

  def test_nil_then_string
    assert_compiles(<<~RUBY, insns: %i[opt_nil_p], result: false)
      def foo(val)
        val.nil?
      end

      foo(nil)
      foo("foo")
    RUBY
  end

  def test_string_concat_utf8
    assert_compiles(<<~RUBY, frozen_string_literal: true, result: true)
      def str_cat_utf8
        s = String.new
        10.times { s << "✅" }
        s
      end

      str_cat_utf8 == "✅" * 10
    RUBY
  end

  def test_string_concat_ascii
    # Constant-get for classes (e.g. String, Encoding) can cause a side-exit in getinlinecache. For now, ignore exits.
    assert_compiles(<<~RUBY, exits: :any)
      str_arg = "b".encode(Encoding::ASCII)
      def str_cat_ascii(arg)
        s = String.new(encoding: Encoding::ASCII)
        10.times { s << arg }
        s
      end

      str_cat_ascii(str_arg) == str_arg * 10
    RUBY
  end

  def test_opt_length_in_method
    assert_compiles(<<~RUBY, insns: %i[opt_length], result: 5)
      def foo(str)
        str.length
      end

      foo("hello, ")
      foo("world")
    RUBY
  end

  def test_opt_regexpmatch2
    assert_compiles(<<~RUBY, insns: %i[opt_regexpmatch2], result: 0)
      def foo(str)
        str =~ /foo/
      end

      foo("foobar")
    RUBY
  end

  def test_expandarray
    assert_compiles(<<~'RUBY', insns: %i[expandarray], result: [1, 2])
      a, b = [1, 2]
    RUBY
  end

  def test_expandarray_nil
    assert_compiles(<<~'RUBY', insns: %i[expandarray], result: [nil, nil])
      a, b = nil
      [a, b]
    RUBY
  end

  def test_getspecial_backref
    assert_compiles("'foo' =~ /(o)./; $&", insns: %i[getspecial], result: "oo")
    assert_compiles("'foo' =~ /(o)./; $`", insns: %i[getspecial], result: "f")
    assert_compiles("'foo' =~ /(o)./; $'", insns: %i[getspecial], result: "")
    assert_compiles("'foo' =~ /(o)./; $+", insns: %i[getspecial], result: "o")
    assert_compiles("'foo' =~ /(o)./; $1", insns: %i[getspecial], result: "o")
    assert_compiles("'foo' =~ /(o)./; $2", insns: %i[getspecial], result: nil)
  end

  def test_compile_getconstant
    assert_compiles(<<~RUBY, insns: %i[getconstant], result: [], call_threshold: 1)
      def get_argv(klass)
        klass::ARGV
      end

      get_argv(Object)
    RUBY
  end

  def test_compile_getconstant_with_sp_offset
    assert_compiles(<<~RUBY, insns: %i[getconstant], result: 2, call_threshold: 1)
      class Foo
        Bar = 1
      end

      2.times do
        s = Foo # this opt_getconstant_path needs warmup, so 2.times is needed
        Class.new(Foo).const_set(:Bar, s::Bar)
      end
    RUBY
  end

  def test_compile_opt_getconstant_path
    assert_compiles(<<~RUBY, insns: %i[opt_getconstant_path], result: 123, call_threshold: 2)
      def get_foo
        FOO
      end

      FOO = 123

      get_foo # warm inline cache
      get_foo
    RUBY
  end

  def test_opt_getconstant_path_slowpath
    assert_compiles(<<~RUBY, result: [42, 42, 1, 1], call_threshold: 2)
      class A
        FOO = 42
        class << self
          def foo
            _foo = nil
            FOO
          end
        end
      end

      result = []

      result << A.foo
      result << A.foo

      class << A
        FOO = 1
      end

      result << A.foo
      result << A.foo

      result
    RUBY
  end

  def test_opt_getconstant_path_general
    assert_compiles(<<~RUBY, result: [1, 1])
      module Base
        Const = 1
      end

      class Sub
        def const
          _const = nil # make a non-entry block for opt_getconstant_path
          Const
        end

        def self.const_missing(n)
          Base.const_get(n)
        end
      end


      sub = Sub.new
      result = []
      result << sub.const # generate the general case
      result << sub.const # const_missing does not invalidate the block
      result
    RUBY
  end

  def test_string_interpolation
    assert_compiles(<<~'RUBY', insns: %i[objtostring anytostring concatstrings], result: "foobar", call_threshold: 2)
      def make_str(foo, bar)
        "#{foo}#{bar}"
      end

      make_str("foo", "bar")
      make_str("foo", "bar")
    RUBY
  end

  def test_string_interpolation_cast
    assert_compiles(<<~'RUBY', insns: %i[objtostring anytostring concatstrings], result: "123")
      def make_str(foo, bar)
        "#{foo}#{bar}"
      end

      make_str(1, 23)
    RUBY
  end

  def test_checkkeyword
    assert_compiles(<<~'RUBY', insns: %i[checkkeyword], result: [2, 5])
      def foo(foo: 1+1)
        foo
      end

      [foo, foo(foo: 5)]
    RUBY
  end

  def test_struct_aref
    assert_compiles(<<~RUBY)
      def foo(obj)
        obj.foo
        obj.bar
      end

      Foo = Struct.new(:foo, :bar)
      foo(Foo.new(123))
      foo(Foo.new(123))
    RUBY
  end

  def test_spilled_struct_aref
    omit("FIXME: https://github.com/Shopify/ruby/issues/977")
    struct_max_embedded_members = (
        GC::INTERNAL_CONSTANTS[:RVARGC_MAX_ALLOCATE_SIZE] -
        GC::INTERNAL_CONSTANTS[:RBASIC_SIZE] -
        GC::INTERNAL_CONSTANTS[:RVALUE_OVERHEAD]
      ) / RbConfig::SIZEOF["void*"]
    assert_compiles(<<~RUBY)
      LargeStruct = Struct.new(:foo, :bar, *(#{struct_max_embedded_members} - 2).times.map { :"m_\#{it}" })

      def foo(obj)
        foo = obj.foo
        raise "Expected 1, got: \#{foo}" unless foo == 1
        bar = obj.bar
        raise "Expected 2, got: \#{bar}" unless bar == 2
      end

      embedded_struct = LargeStruct.new(1, 2)
      # Bump RCLASS_MAX_IV_COUNT for LargeStruct
      embedded_struct.instance_variable_set(:@test, 1)

      # Next allocation reserves space for the imemo/fields reference.
      heap_struct = LargeStruct.new(1, 2)

      RubyVM::YJIT.reset_stats!

      foo(embedded_struct)
      foo(embedded_struct)
      foo(heap_struct)
      foo(heap_struct)
    RUBY
  end

  def test_struct_aset
    assert_compiles(<<~RUBY)
      def foo(obj)
        obj.foo = 123
        obj.bar = 123
      end

      Foo = Struct.new(:foo, :bar)
      foo(Foo.new(123))
      foo(Foo.new(123))
    RUBY
  end

  def test_struct_aset_guards_recv_is_not_frozen
    assert_compiles(<<~RUBY, result: :ok, exits: { opt_send_without_block: 1 })
      def foo(obj)
        obj.foo = 123
      end

      Foo = Struct.new(:foo)
      obj = Foo.new(123)
      100.times do
        foo(obj)
      end
      obj.freeze
      begin
        foo(obj)
      rescue FrozenError
        :ok
      end
    RUBY
  end

  def test_getblockparam
    assert_compiles(<<~'RUBY', insns: [:getblockparam])
      def foo &blk
        2.times do
          blk
        end
      end

      foo {}
      foo {}
    RUBY
  end

  def test_getblockparamproxy
    assert_compiles(<<~'RUBY', insns: [:getblockparamproxy], exits: {})
      def foo &blk
        p blk.call
        p blk.call
      end

      foo { 1 }
      foo { 2 }
    RUBY
  end

  def test_ifunc_getblockparamproxy
    assert_compiles(<<~'RUBY', insns: [:getblockparamproxy], exits: {})
      class Foo
        include Enumerable

        def each(&block)
          block.call 1
          block.call 2
          block.call 3
        end
      end

      foo = Foo.new
      foo.map { _1 * 2 }
      foo.map { _1 * 2 }
    RUBY
  end

  def test_send_blockarg
    assert_compiles(<<~'RUBY', insns: [:getblockparamproxy, :send], exits: {})
      def bar
      end

      def foo &blk
        bar(&blk)
        bar(&blk)
      end

      foo
      foo

      foo { }
      foo { }
    RUBY
  end

  def test_send_splat
    assert_compiles(<<~'RUBY', result: "3#1,2,3/P", exits: {})
      def internal_method(*args)
        "#{args.size}##{args.join(",")}"
      end

      def jit_method
        send(:internal_method, *[1, 2, 3]) + "/P"
      end

      jit_method
    RUBY
  end

  def test_send_multiarg
    assert_compiles(<<~'RUBY', result: "3#1,2,3/Q")
      def internal_method(*args)
        "#{args.size}##{args.join(",")}"
      end

      def jit_method
        send(:internal_method, 1, 2, 3) + "/Q"
      end

      jit_method
    RUBY
  end

  def test_send_kwargs
    # For now, this side-exits when calls include keyword args
    assert_compiles(<<~'RUBY', result: "2#a:1,b:2/A")
      def internal_method(**kw)
        "#{kw.size}##{kw.keys.map { |k| "#{k}:#{kw[k]}" }.join(",")}"
      end

      def jit_method
        send(:internal_method, a: 1, b: 2) + "/A"
      end
      jit_method
    RUBY
  end

  def test_send_kwargs_in_receiver_only
    assert_compiles(<<~'RUBY', result: "0/RK", exits: {})
      def internal_method(**kw)
        "#{kw.size}"
      end

      def jit_method
        send(:internal_method) + "/RK"
      end
      jit_method
    RUBY
  end

  def test_send_with_underscores
    assert_compiles(<<~'RUBY', result: "0/RK", exits: {})
      def internal_method(**kw)
        "#{kw.size}"
      end

      def jit_method
        __send__(:internal_method) + "/RK"
      end
      jit_method
    RUBY
  end

  def test_send_kwargs_splat
    # For now, this side-exits when calling with a splat
    assert_compiles(<<~'RUBY', result: "2#a:1,b:2/B")
      def internal_method(**kw)
        "#{kw.size}##{kw.keys.map { |k| "#{k}:#{kw[k]}" }.join(",")}"
      end

      def jit_method
        send(:internal_method, **{ a: 1, b: 2 }) + "/B"
      end
      jit_method
    RUBY
  end

  def test_forwarding_callee_does_not_map_arguments_to_locals
    assert_compiles(
      <<~'RUBY', call_threshold: 1, code_gc: true, result: [:ok, :ok], verify_ctx: true
      class ForwardingReceiver
        def foo(...) = :ok
      end

      def delegate(...)
        receiver = ForwardingReceiver.new
        if defined?(receiver.foo)
          receiver.foo(...)
        else
          receiver.__send__(:foo, ...)
        end
      end

      2.times.map { delegate(nil, "string") }
      RUBY
    )
  end

  def test_send_block
    # Setlocal_wc_0 sometimes side-exits on write barrier
    assert_compiles(<<~'RUBY', result: "b:n/b:y/b:y/b:n")
      def internal_method(&b)
        "b:#{block_given? ? "y" : "n"}"
      end

      def jit_method
        b7 = proc { 7 }
        [
          send(:internal_method),
          send(:internal_method, &b7),
          send(:internal_method) { 7 },
          send(:internal_method, &nil),
        ].join("/")
      end
      jit_method
    RUBY
  end

  def test_send_block_calling
    assert_compiles(<<~'RUBY', result: "1a2", exits: {})
      def internal_method
        out = yield
        "1" + out + "2"
      end

      def jit_method
        __send__(:internal_method) { "a" }
      end
      jit_method
    RUBY
  end

  def test_send_block_only_receiver
    assert_compiles(<<~'RUBY', result: "b:n", exits: {})
      def internal_method(&b)
        "b:#{block_given? ? "y" : "n"}"
      end

      def jit_method
        send(:internal_method)
      end
      jit_method
    RUBY
  end

  def test_send_block_only_sender
    assert_compiles(<<~'RUBY', result: "Y/Y/Y/Y", exits: {})
      def internal_method
        "Y"
      end

      def jit_method
        b7 = proc { 7 }
        [
          send(:internal_method),
          send(:internal_method, &b7),
          send(:internal_method) { 7 },
          send(:internal_method, &nil),
        ].join("/")
      end
      jit_method
    RUBY
  end

  def test_multisend
    assert_compiles(<<~'RUBY', result: "77")
      def internal_method
        "7"
      end

      def jit_method
        send(:send, :internal_method) + send(:send, :send, :internal_method)
      end
      jit_method
    RUBY
  end

  def test_getivar_opt_plus
    assert_no_exits(<<~RUBY)
      class TheClass
        def initialize
            @levar = 1
        end

        def get_sum
            sum = 0
            # The type of levar is unknown,
            # but this still should not exit
            sum += @levar
            sum
        end
      end

      obj = TheClass.new
      obj.get_sum
    RUBY
  end

  def test_super_iseq
    assert_compiles(<<~'RUBY', insns: %i[invokesuper opt_plus opt_mult], result: 15)
      class A
        def foo
          1 + 2
        end
      end

      class B < A
        def foo
          super * 5
        end
      end

      B.new.foo
    RUBY
  end

  def test_super_with_alias
    assert_compiles(<<~'RUBY', insns: %i[invokesuper opt_plus opt_mult], result: 15)
      class A
        def foo = 1 + 2
      end

      module M
        def foo = super() * 5
        alias bar foo

        def foo = :bad
      end

      A.prepend M

      A.new.bar
    RUBY
  end

  def test_super_cfunc
    assert_compiles(<<~'RUBY', insns: %i[invokesuper], result: "Hello")
      class Gnirts < String
        def initialize
          super(-"olleH")
        end

        def to_s
          super().reverse
        end
      end

      Gnirts.new.to_s
    RUBY
  end

  def test_super_with_nil_block_arg_and_receiver_like_arg
    # [Bug #22712]
    # The first argument is an instance of the class with the method
    assert_compiles(<<~'RUBY', insns: %i[invokesuper], result: %i[no_block no_block])
      class A
        def foo(x) = block_given? ? yield : :no_block
      end

      class B < A
        def foo(x) = super(x, &nil)
      end

      b = B.new
      [b.foo(b) { :from_caller }, b.foo(1) { :from_caller }]
    RUBY
  end

  def test_super_with_block_arg_checks_self_not_first_arg
    # [Bug #22712]
    # With a block argument, the first argument used to be checked in place
    # of `self`, running Array#include? on an Integer.
    assert_compiles(<<~'RUBY', result: "Integer (expected Sub)")
      class Sub < Array
        def include?(x) = 0x6f56.instance_exec { super(x, &nil) }
      end

      sub = Sub.new
      begin
        sub.include?(sub)
      rescue TypeError => e
        e.message[/\w+ \(expected \w+\)/]
      end
    RUBY
  end

  def test_super_bmethod
    # Bmethod defined at class scope
    assert_compiles(<<~'RUBY', insns: %i[invokesuper], result: true, exits: {})
      class SuperItself
        define_method(:itself) { super() }
      end

      obj = SuperItself.new
      obj.itself
      obj.itself == obj
    RUBY

    # Bmethod defined inside a method (the block's local_iseq is ISEQ_TYPE_METHOD
    # but the CME is at the bmethod frame, not the enclosing method's frame)
    assert_compiles(<<~'RUBY', insns: %i[invokesuper], result: "Base#foo via bmethod", exits: {})
      class Base
        def foo = "Base#foo"
      end

      class SetupHelper
        def add_bmethod_to(klass)
          klass.define_method(:foo) { super() + " via bmethod" }
        end
      end

      class Target < Base; end

      SetupHelper.new.add_bmethod_to(Target)
      obj = Target.new
      obj.foo
      obj.foo
    RUBY
  end

  def test_super_in_block_self_switch
    # [Bug #22562] Compile `super` in a block with a `self` that passes the
    # is-a check, then run the same code with `self` switched to an Integer.
    test_src = <<~'RUBY'
      module SelfSwitchFirst
        def first(new_self) = new_self.instance_exec { super() }
      end

      class SuperSelfSwitch < Array
        include SelfSwitchFirst
      end

      obj = SuperSelfSwitch.new.push(:elem)
      obj.first(obj)
      result = [obj.first(obj)]
      begin
        obj.first(0)
      rescue TypeError => e
        result << e.message[/\w+ \(expected \w+\)/]
      end
      result
    RUBY
    stats = assert_compiles(
      test_src,
      result: [:elem, "Integer (expected Array)"],
      exits: { invokesuper: 1 }
    )
    assert_equal(1, stats[:guard_invokesuper_self_not_kind_of])
  end

  def test_bmethod_super_block_forwarding
    # super() in a block method forwards the block handler of environment
    # it is in. In this test, the block is in a class, which never has
    # a block handler, so Parent#foo gets no block.
    assert_compiles(<<~RUBY, result: nil)
      class Parent
        def foo = defined?(yield)
      end

      class BmethodSuper < Parent
        define_method(:foo) { super() }
      end

      BmethodSuper.new.foo {}
    RUBY

    # For contrast, the super() here forwards the block passed to add_then_override
    # because block with super() is rooted in add_then_override, a "def" method.
    assert_compiles(<<~RUBY, result: [1, 2])
      def add_then_override(object)
        object.define_singleton_method(:then) { super() }
      end

      add_then_override(one = Object.new) { 1 }
      add_then_override(two = Object.new) { 2 }
      [one.then {}, two.then {}]
    RUBY
  end

  def test_bug_22116
    # Regression test from report which used to crash during environment escape
    # to pass block to Hash.new
    assert_compiles(<<~RUBY, call_threshold: 1)
      class C
        def foo
          Hash.new {|h, k| h[k] = [] }
        end
      end

      class D < C
        define_method(:foo) do
          super()
        end
      end

      D.new.foo
    RUBY
  end

  # Tests calling a variadic cfunc with many args
  def test_build_large_struct
    assert_compiles(<<~RUBY, insns: %i[opt_send_without_block], call_threshold: 2)
      ::Foo = Struct.new(:a, :b, :c, :d, :e, :f, :g, :h)

      def build_foo
        ::Foo.new(:a, :b, :c, :d, :e, :f, :g, :h)
      end

      build_foo
      build_foo
    RUBY
  end

  def test_fib_recursion
    assert_compiles(<<~'RUBY', insns: %i[opt_le opt_minus opt_plus opt_send_without_block], result: 34)
      def fib(n)
        return n if n <= 1
        fib(n-1) + fib(n-2)
      end

      fib(9)
    RUBY
  end

  def test_optarg_and_kwarg
    assert_no_exits(<<~'RUBY')
      def opt_and_kwarg(a, b=nil, c: nil)
      end

      2.times do
        opt_and_kwarg(1, 2, c: 3)
      end
    RUBY
  end

  def test_cfunc_kwarg
    assert_no_exits('{}.store(:value, foo: 123)')
    assert_no_exits('{}.store(:value, foo: 123, bar: 456, baz: 789)')
    assert_no_exits('{}.merge(foo: 123)')
    assert_no_exits('{}.merge(foo: 123, bar: 456, baz: 789)')
  end

  # regression test simplified from URI::Generic#hostname=
  def test_ctx_different_mappings
    assert_compiles(<<~'RUBY', frozen_string_literal: true)
      def foo(v)
        !(v&.start_with?('[')) && v&.index(':')
      end

      foo(nil)
      foo("example.com")
    RUBY
  end

  def test_no_method_lookup_invalidation_on_extend_without_singleton_class
    # [Bug #22465]
    assert_compiles(<<~'RUBY', exits: :any, result: [0, true])
      def lookup(hash) = hash.fetch(0, nil)
      lookup({})
      invalidations = -> { RubyVM::YJIT.runtime_stats(:invalidate_method_lookup) }
      m = Module.new { def fetch(*) = :unused }

      # Nothing could have cached a lookup through the new singleton class
      before = invalidations.()
      {}.extend(m)
      fresh = invalidations.() - before

      # A method lookup could have gone through the existing singleton class
      h = {}
      h.singleton_class
      lookup({})
      before = invalidations.()
      h.extend(m)
      existing = invalidations.() - before

      [fresh, existing > 0]
    RUBY
  end

  def test_no_excessive_opt_getinlinecache_invalidation
    assert_compiles(<<~'RUBY', exits: :any, result: :ok)
      objects = [Object.new, Object.new]

      objects.each do |o|
        class << o
          def foo
            Object
          end
        end
      end

      9000.times {
        objects[0].foo
        objects[1].foo
      }

      stats = RubyVM::YJIT.runtime_stats
      return :ok unless stats[:all_stats]
      return :ok if stats[:invalidation_count] < 10

      :fail
    RUBY
  end

  def test_int_equal
    assert_compiles(<<~'RUBY', exits: :any, result: [true, false, true, false, true, false, true, false])
      def eq(a, b)
        a == b
      end

      def eqq(a, b)
        a === b
      end

      big1 = 2 ** 65
      big2 = big1 + 1
      [eq(1, 1), eq(1, 2), eq(big1, big1), eq(big1, big2), eqq(1, 1), eqq(1, 2), eqq(big1, big1), eqq(big1, big2)]
    RUBY
  end

  def test_opt_case_dispatch
    assert_compiles(<<~'RUBY', exits: :any, result: [:"1", "2", 3])
      def case_dispatch(val)
        case val
        when 1
          :"#{val}"
        when 2
          "#{val}"
        else
          val
        end
      end

      [case_dispatch(1), case_dispatch(2), case_dispatch(3)]
    RUBY
  end

  def test_opt_case_dispatch_all_byte_values
    branches = 256.times.map { |value| "when #{value} then #{value}" }.join("\n")
    assert_compiles(<<~RUBY, exits: :any, result: :ok)
      def case_dispatch(value)
        case value
        #{branches}
        end
      end

      values = (0...256).to_a
      return :wrong_result unless values.map { |value| case_dispatch(value) } == values

      stats = RubyVM::YJIT.runtime_stats
      return :early_fallback if stats[:all_stats] && !stats[:num_opt_case_dispatch_megamorphic].zero?
      return :wrong_else unless 2.times.map { case_dispatch(256) } == [nil, nil]
      return :ok unless stats[:all_stats]
      RubyVM::YJIT.runtime_stats[:num_opt_case_dispatch_megamorphic].positive? ? :ok : :missing_fallback
    RUBY
  end

  def test_max_compile_time
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok)
      def compile_for(ns)
        total = RubyVM::YJIT.total_compile_time_ns
        target = total + ns
        while true
          return unless eval('compiled_iseq? { nil.to_i }')
          return if RubyVM::YJIT.total_compile_time_ns > target
        end
      end

      return :not_compiled1 unless eval('compiled_iseq? { nil.to_i }')

      # Compilation between reading the total and setting the budget eats into it, so be generous here
      RubyVM::YJIT.max_compile_time_ns = RubyVM::YJIT.total_compile_time_ns + 1_000_000_000

      return :not_compiled2 unless eval('compiled_iseq? { nil.to_i }')

      RubyVM::YJIT.max_compile_time_ns = RubyVM::YJIT.total_compile_time_ns + 1_000_000
      compile_for(2_000_000)

      return :not_over unless RubyVM::YJIT.total_compile_time_ns >= RubyVM::YJIT.max_compile_time_ns

      return :did_compile1 if eval('compiled_iseq? { nil.to_i }')

      RubyVM::YJIT.max_compile_time_ns = RubyVM::YJIT.total_compile_time_ns + 1_000_000_000
      return :not_compiled3 unless eval('compiled_iseq? { nil.to_i }')

      RubyVM::YJIT.max_compile_time_ns = 1
      return :did_compile2 if eval('compiled_iseq? { nil.to_i }')

      RubyVM::YJIT.max_compile_time_ns = 0
      return :not_compiled4 unless eval('compiled_iseq? { nil.to_i }')

      :ok
    RUBY
  end

  def test_max_compile_time_when_not_enabled
    assert_separately(["--disable-all", "--yjit-disable"], <<~'RUBY')
      assert_equal false, RubyVM::YJIT.enabled?
      RubyVM::YJIT.max_compile_time_ns = 42
      assert_equal 42, RubyVM::YJIT.max_compile_time_ns
    RUBY
  end

  def test_code_gc
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok)
      return :not_paged unless add_pages(100) # prepare freeable pages
      RubyVM::YJIT.code_gc # first code GC
      return :not_compiled1 unless compiles { nil } # should be JITable again

      RubyVM::YJIT.code_gc # second code GC
      return :not_compiled2 unless compiles { nil } # should be JITable again

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count != 2

      :ok
    RUBY
  end

  def test_on_stack_code_gc_call
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok)
      fiber = Fiber.new {
        # Loop to call the same basic block again after Fiber.yield
        while true
          Fiber.yield(nil.to_i)
        end
      }

      return :not_paged1 unless add_pages(400) # go to a page without initial ocb code
      return :broken_resume1 if fiber.resume != 0 # JIT the fiber
      RubyVM::YJIT.code_gc # first code GC, which should not free the fiber page
      return :broken_resume2 if fiber.resume != 0 # The code should be still callable

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count != 1

      :ok
    RUBY
  end

  def test_on_stack_code_gc_twice
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok)
      fiber = Fiber.new {
        # Loop to call the same basic block again after Fiber.yield
        while Fiber.yield(nil.to_i); end
      }

      return :not_paged1 unless add_pages(400) # go to a page without initial ocb code
      return :broken_resume1 if fiber.resume(true) != 0 # JIT the fiber
      RubyVM::YJIT.code_gc # first code GC, which should not free the fiber page

      return :not_paged2 unless add_pages(300) # add some stuff to be freed
      # Not calling fiber.resume here to test the case that the YJIT payload loses some
      # information at the previous code GC. The payload should still be there, and
      # thus we could know the fiber ISEQ is still on stack on this second code GC.
      RubyVM::YJIT.code_gc # second code GC, which should still not free the fiber page

      return :not_paged3 unless add_pages(200) # attempt to overwrite the fiber page (it shouldn't)
      return :broken_resume2 if fiber.resume(true) != 0 # The fiber code should be still fine

      return :broken_resume3 if fiber.resume(false) != nil # terminate the fiber
      RubyVM::YJIT.code_gc # third code GC, freeing a page that used to be on stack

      return :not_paged4 unless add_pages(100) # check everything still works

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count != 3

      :ok
    RUBY
  end

  def test_disable_code_gc_with_many_iseqs
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok, mem_size: 1, code_gc: false)
      fiber = Fiber.new {
        # Loop to call the same basic block again after Fiber.yield
        while true
          Fiber.yield(nil.to_i)
        end
      }

      return :not_paged1 unless add_pages(250) # use some pages
      return :broken_resume1 if fiber.resume != 0 # leave an on-stack code as well

      add_pages(2000) # use a whole lot of pages to run out of 1MiB
      return :broken_resume2 if fiber.resume != 0 # on-stack code should be callable

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count != 0

      :ok
    RUBY
  end

  def test_code_gc_with_many_iseqs
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: :ok, mem_size: 1, code_gc: true)
      fiber = Fiber.new {
        # Loop to call the same basic block again after Fiber.yield
        while true
          Fiber.yield(nil.to_i)
        end
      }

      return :not_paged1 unless add_pages(250) # use some pages
      return :broken_resume1 if fiber.resume != 0 # leave an on-stack code as well

      add_pages(2000) # use a whole lot of pages to run out of 1MiB
      return :broken_resume2 if fiber.resume != 0 # on-stack code should be callable

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count == 0

      :ok
    RUBY
  end

  def test_code_gc_with_auto_compact
    omit "compaction is not supported on this platform" unless GC.respond_to?(:compact)

    assert_compiles((code_gc_helpers + <<~'RUBY'), exits: :any, result: :ok, mem_size: 1, code_gc: true)
      # Test ISEQ moves in the middle of code GC
      GC.auto_compact = true

      fiber = Fiber.new {
        # Loop to call the same basic block again after Fiber.yield
        while true
          Fiber.yield(nil.to_i)
        end
      }

      return :not_paged1 unless add_pages(250) # use some pages
      return :broken_resume1 if fiber.resume != 0 # leave an on-stack code as well

      add_pages(2000) # use a whole lot of pages to run out of 1MiB
      return :broken_resume2 if fiber.resume != 0 # on-stack code should be callable

      code_gc_count = RubyVM::YJIT.runtime_stats[:code_gc_count]
      return :"code_gc_#{code_gc_count}" if code_gc_count == 0

      :ok
    RUBY
  end

  def test_code_gc_partial_last_page
    # call_threshold: 2 to avoid JIT-ing code_gc itself. If code_gc were JITed right before
    # code_gc is called, the last page would be on stack.
    assert_compiles(<<~'RUBY', exits: :any, result: :ok, call_threshold: 2)
      # Leave a bunch of off-stack pages
      i = 0
      while i < 1000
        eval("x = proc { 1.to_s }; x.call; x.call")
        i += 1
      end

      # On Linux, memory page size != code page size. So the last code page could be partially
      # mapped. This call tests that assertions and other things work fine under the situation.
      RubyVM::YJIT.code_gc

      :ok
    RUBY
  end

  def test_trace_script_compiled # not ISEQ_TRACE_EVENTS
    assert_compiles(<<~'RUBY', exits: :any, result: :ok)
      @eval_counter = 0
      def eval_script
        eval('@eval_counter += 1')
      end

      @trace_counter = 0
      trace = TracePoint.new(:script_compiled) do |t|
        @trace_counter += 1
      end

      eval_script # JIT without TracePoint
      trace.enable
      eval_script # call with TracePoint
      trace.disable

      return :"eval_#{@eval_counter}" if @eval_counter != 2
      return :"trace_#{@trace_counter}" if @trace_counter != 1

      :ok
    RUBY
  end

  def test_trace_b_call # ISEQ_TRACE_EVENTS
    assert_compiles(<<~'RUBY', exits: :any, result: :ok)
      @call_counter = 0
      def block_call
        1.times { @call_counter += 1 }
      end

      @trace_counter = 0
      trace = TracePoint.new(:b_call) do |t|
        @trace_counter += 1
      end

      block_call # JIT without TracePoint
      trace.enable
      block_call # call with TracePoint
      trace.disable

      return :"call_#{@call_counter}" if @call_counter != 2
      return :"trace_#{@trace_counter}" if @trace_counter != 1

      :ok
    RUBY
  end

  def test_send_to_call
    assert_compiles(<<~'RUBY', result: :ok)
      ->{ :ok }.send(:call)
    RUBY
  end

  def test_invokeblock_many_locals
    # [Bug #19299]
    assert_compiles(<<~'RUBY', result: :ok)
      def foo
        yield
      end

      foo do
        a1=a2=a3=a4=a5=a6=a7=a8=a9=a10=a11=a12=a13=a14=a15=a16=a17=a18=a19=a20=a21=a22=a23=a24=a25=a26=a27=a28=a29=a30 = :ok
        a30
      end
    RUBY
  end

  def test_invokeblock_ifunc_keywords
    assert_compiles(<<~'RUBY', result: [[[[], {key: 1}], [[], {key: 2}]], [[[], {key: 3}]]])
      class Items
        include Enumerable
        def each
          i = 1
          while i <= 3
            yield [], key: i
            i += 1
          end
        end
      end
      Items.new.each_slice(2).to_a
    RUBY
  end

  def test_bug_19316
    n = 2 ** 64
    # foo's extra param and the splats are relevant
    assert_compiles(<<~'RUBY', result: [[n, -n], [n, -n]], exits: :any)
      def foo(_, a, b, c)
        [a & b, ~c]
      end

      n = 2 ** 64
      args = [0, -n, n, n-1]

      GC.stress = true
      [foo(*args), foo(*args)]
    RUBY
  end

  def test_gc_compact_cyclic_branch
    omit "compaction is not supported on this platform" unless GC.respond_to?(:compact)

    assert_compiles(<<~'RUBY', result: 2)
      def foo
        i = 0
        while i < 2
          i += 1
        end
        i
      end

      foo
      GC.compact
      foo
    RUBY
  end

  def test_guard_does_not_keep_class_alive
    omit "default GC only" unless GC.config[:implementation] == "default"

    assert_compiles(<<~'RUBY', result: [true, true, true], exits: :any)
      class Parent; def foo = 1; end
      def subclasses_of(klass) = klass.subclasses
      def call_foo(obj) = obj.foo
      def make(klass) = klass.new
      # On another thread, so that this stack has no references to the classes
      def apart(&blk) = Thread.new(&blk).value

      counts = [
        -> { subclasses_of(Class.new(Parent)) }, # the guard compares the receiver
        -> { call_foo(Class.new(Parent).allocate) }, # the guard compares the receiver's class
        -> { make(Class.new(Parent)) }, # opt_new
      ].map do |body|
        20.times { apart { body.call; nil } }
        4.times { GC.start }
        Parent.subclasses.size
      end

      # The call sites still work after the GC cleared their guards
      live = Class.new(Parent)
      ok = 10.times.all? { subclasses_of(live) == [] && call_foo(live.new) == 1 && make(live).is_a?(live) }

      # A stale reference on the machine stack may keep one class alive
      [counts.max <= 1, ok, RubyVM::YJIT.runtime_stats[:weak_ref_cleared_count] > 0]
    RUBY
  end

  def test_guard_fails_for_class_at_address_of_freed_class
    assert_compiles(<<~'RUBY', result: [2], exits: :any)
      class Parent; def foo = 1; end
      class Other; def foo = 2; end
      def call_foo(obj) = obj.foo
      def apart(&blk) = Thread.new(&blk).value

      3.times { call_foo(Parent.new) }
      4.times { GC.start } # promote the ISEQ of call_foo

      # The old ISEQ now refers to young classes, which a minor GC frees
      apart { 4.times { call_foo(Class.new(Parent).new) }; nil }
      GC.start(full_mark: false)

      apart { 2000.times.map { call_foo(Class.new(Other).new) }.uniq }
    RUBY
  end

  def test_guard_with_weak_reference_and_compaction
    omit "compaction is not supported on this platform" unless GC.respond_to?(:verify_compaction_references)

    assert_compiles(<<~'RUBY', result: [1, 2, 0], exits: :any)
      class Parent; def foo = 1; def self.bar = 2; end
      def call_foo(obj) = obj.foo
      def call_bar(klass) = klass.bar
      def apart(&blk) = Thread.new(&blk).value

      kept = Class.new(Parent)
      obj = kept.new
      call_foo(obj)
      call_bar(kept)
      apart { 3.times { klass = Class.new(Parent); call_foo(klass.new); call_bar(klass) }; nil }
      4.times { GC.start }
      GC.verify_compaction_references(expand_heap: true, toward: :empty)

      # The guards still pass for the moved class, so nothing new is compiled
      blocks = RubyVM::YJIT.runtime_stats[:compiled_block_count]
      [call_foo(obj), call_bar(kept), RubyVM::YJIT.runtime_stats[:compiled_block_count] - blocks]
    RUBY
  end

  def test_guard_with_weak_reference_and_ractors
    omit "default GC only" unless GC.config[:implementation] == "default"

    assert_compiles(<<~'RUBY', result: [0, [0, 0, 0], 0], exits: :any)
      Warning[:experimental] = false
      class Parent; def foo = 1; def self.bar = 10; end
      class Other; def foo = 2; def self.bar = 20; end
      def call_foo(obj) = obj.foo
      def call_bar(klass) = klass.bar
      # Counts the calls that a class at the address of a freed one dispatched wrongly
      def churn(gc_every)
        200.times.count do |i|
          parent, foo = i.odd? ? [Parent, 1] : [Other, 2]
          klass = Class.new(parent)
          GC.start if i % gc_every == 0
          call_foo(klass.new) != foo || call_bar(klass) != foo * 10
        end
      end

      ractors = 3.times.map { Ractor.new { churn(50) } }
      bad = churn(20)
      bads = ractors.map(&:value)
      4.times { GC.start }
      [bad, bads, churn(20)]
    RUBY
  end

  def test_gc_compact_read_barrier_under_jit_frame
    omit "compaction is not supported on this platform" unless GC.respond_to?(:compact)

    # Sweeping the dropped fstrings reads the fstring table on a locked page
    assert_compiles(<<~'RUBY', exits: :any, result: :ok)
      def churn(n) = n.times.map { |i| -"str#{i}" }

      def compact_in_jit
        churn(20_000)
        GC.compact
      end

      20.times { compact_in_jit }
      :ok
    RUBY
  end

  def test_invalidate_cyclic_branch
    assert_compiles(<<~'RUBY', result: 2, exits: { opt_plus: 1 })
      def foo
        i = 0
        while i < 2
          i += 1
        end
        i
      end

      foo
      class Integer
        def +(x) = self - -x
      end
      foo
    RUBY
  end

  def test_tracing_str_uplus
    assert_compiles(<<~RUBY, frozen_string_literal: true, result: :ok, exits: { putspecialobject: 1 })
      def str_uplus
        _ = 1
        _ = 2
        ret = [+"frfr", __LINE__]
        _ = 3
        _ = 4

        ret
      end

      str_uplus
      require 'objspace'
      ObjectSpace.trace_object_allocations_start

      str, expected_line = str_uplus
      alloc_line = ObjectSpace.allocation_sourceline(str)

      if expected_line == alloc_line
        :ok
      else
        [expected_line, alloc_line]
      end
    RUBY
  end

  def test_str_uplus_subclass
    assert_compiles(<<~RUBY, frozen_string_literal: true, result: :subclass)
      class S < String
        def encoding
          :subclass
        end
      end

      def test(str)
        (+str).encoding
      end

      test ""
      test S.new
    RUBY
  end

  def test_return_to_invalidated_block
    # [Bug #19463]
    assert_compiles(<<~RUBY, result: [1, 1, :ugokanai], exits: { definesmethod: 1, getlocal_WC_0: 1 })
      klass = Class.new do
        def self.lookup(hash, key) = hash[key]

        def self.foo(a, b) = []

        def self.test(hash, key)
          [lookup(hash, key), key, "".freeze]
          # 05 opt_send_without_block :lookup
          # 07 getlocal_WC_0          :hash
          # 09 opt_str_freeze         ""
          # 12 newarray               3
          # 14 leave
          #
          # YJIT will put instructions (07..14) into a block.
          # When String#freeze is redefined from within lookup(),
          # the return address to the block is still on-stack. We rely
          # on invalidation patching the code at the return address
          # to service this situation correctly.
        end
      end

      # get YJIT to compile test()
      hash = { 1 => [] }
      31.times { klass.test(hash, 1) }

      # inject invalidation into lookup()
      evil_hash = Hash.new do |_, key|
        class String
          undef :freeze
          def freeze = :ugokanai
        end

        key
      end
      klass.test(evil_hash, 1)
    RUBY
  end

  def test_return_to_invalidated_frame
    assert_compiles(code_gc_helpers + <<~RUBY, exits: :any, result: :ok)
      def jump
        [] # something not inlined
      end

      def entry(code_gc)
        jit_exception(code_gc)
        jump # faulty jump after code GC. #jit_exception should not come back.
      end

      def jit_exception(code_gc)
        if code_gc
          tap do
            RubyVM::YJIT.code_gc
            break # jit_exec_exception catches TAG_BREAK and re-enters JIT code
          end
        end
      end

      add_pages(100)
      jump           # Compile #jump in a non-first page
      add_pages(100)
      entry(false)   # Compile #entry and its call to #jump in another page
      entry(true)    # Free #jump but not #entry

      :ok
    RUBY
  end

  def test_setivar_on_class
    # Bug in https://github.com/ruby/ruby/pull/8152
    assert_compiles(<<~RUBY, result: :ok)
      class Base
        def self.or_equal
          @or_equal ||= Object.new
        end
      end

      Base.or_equal # ensure compiled

      class Child < Base
      end

      200.times do |iv| # Need to be more than MAX_IVAR
        Child.instance_variable_set("@_iv_\#{iv}", Object.new)
      end

      Child.or_equal
      :ok
    RUBY
  end

  def test_nested_send
    #[Bug #19464]
    assert_compiles(<<~RUBY, result: [:ok, :ok], exits: { defineclass: 1 })
      klass = Class.new do
        class << self
          alias_method :my_send, :send

          def bar = :ok

          def foo = bar
        end
      end

      with_break = -> { break klass.send(:my_send, :foo) }
      wo_break = -> { klass.send(:my_send, :foo) }

      [with_break[], wo_break[]]
    RUBY
  end

  def test_str_concat_encoding_mismatch
    assert_compiles(<<~'RUBY', result: "incompatible character encodings: BINARY (ASCII-8BIT) and EUC-JP")
      def bar(a, b)
        a << b
      rescue => e
        e.message
      end

      def foo(a, b, h)
        h[nil]
        bar(a, b) # Ruby call, not set cfp->pc
      end

      h = Hash.new { nil }
      foo("\x80".b, "\xA1A1".dup.force_encoding("EUC-JP"), h)
      foo("\x80".b, "\xA1A1".dup.force_encoding("EUC-JP"), h)
    RUBY
  end

  # [Bug #22551]
  def test_str_concat_keeps_coderange
    # String#valid_encoding? and such can't tell whether the code range is
    # cached since they scan the string when it isn't, so look at the flags.
    assert_compiles(<<~'RUBY', insns: %i[opt_ltlt], result: %w[7bit valid valid valid valid broken unknown unknown], exits: :any)
      require 'objspace'

      # The script runs in the C locale, so say which encoding every string is in.
      def coderange(str) = ObjectSpace.dump(str)[/"coderange":"(\w+)"/, 1]
      def scanned(str) = str.dup.force_encoding("UTF-8").tap(&:valid_encoding?)
      def unscanned(str) = [str].pack("a*").force_encoding("UTF-8")
      def append(a, b) = a << b

      [
        append(scanned("abc"), scanned("def")),
        append(scanned("abc"), scanned("\u00e9")),
        append(scanned("\u00e9"), scanned("abc")),
        append(scanned("\u00e9"), scanned("\u00e9")),
        append(scanned("\u00e9"), unscanned("\u00e9")),
        append(scanned("\u00e9"), scanned("\xE3")),
        # A receiver that hasn't been scanned might be broken, so it stays unscanned.
        append(unscanned("\u00e9"), scanned("\u00e9")),
        append(unscanned("\xE3"), scanned("\u00e9")),
      ].map { |str| coderange(str) }
    RUBY
  end

  def test_str_concat_encodings_with_same_inline_bits
    # Every encoding with an index of 127 or more has the same encoding bits in
    # the flags of its strings, so those bits can't tell two of them apart.
    assert_compiles(<<~'RUBY', insns: %i[opt_ltlt], result: :compatibility_error)
      def append(a, b) = a << b

      require "-test-/string"

      padding = [127 - Encoding.list.size, 0].max
      enc1, enc2 = Array.new(padding + 2) { |i| Bug::String.rb_define_dummy_encoding("YJIT_DUMMY_#{i}") }.last(2)

      append(+"a", "b")
      begin
        append("a".dup.force_encoding(enc1), "b".dup.force_encoding(enc2).tap(&:valid_encoding?))
        :no_error
      rescue Encoding::CompatibilityError
        :compatibility_error
      end
    RUBY
  end

  def test_str_concat_broken_strings_into_valid
    # Two halves of one character. The result must not be left marked broken.
    assert_compiles(<<~'RUBY', insns: %i[opt_ltlt], result: [false, false, true, "\u3042"])
      def append(a, b) = a << b

      head = "\xE3".dup.force_encoding("UTF-8")
      tail = "\x81\x82".dup.force_encoding("UTF-8")
      head_valid = head.valid_encoding?
      tail_valid = tail.valid_encoding?
      append(head, tail)
      [head_valid, tail_valid, head.valid_encoding?, head]
    RUBY
  end

  def test_str_concat_empty_string_to_frozen
    assert_compiles(<<~'RUBY', insns: %i[opt_ltlt], result: :frozen_error)
      def append(a, b) = a << b

      append(+"a", "b")
      begin
        append("a".freeze, "")
        :no_error
      rescue FrozenError
        :frozen_error
      end
    RUBY
  end

  def test_io_reopen_clobbering_singleton_class
    assert_compiles(<<~RUBY, result: [:ok, :ok], exits: { definesmethod: 1, opt_eq: 2 })
      def $stderr.to_i = :i

      def test = $stderr.to_i

      [test, test]
      $stderr.reopen($stderr.dup)
      [test, test].map { :ok unless _1 == :i }
    RUBY
  end

  def test_proc_block_arg
    assert_compiles(<<~RUBY, result: [:proc, :no_block])
      def yield_if_given = block_given? ? yield : :no_block

      def call(block_arg = nil) = yield_if_given(&block_arg)

      [call(-> { :proc }), call]
    RUBY
  end

  def test_opt_mult_overflow
    assert_no_exits('0xfff_ffff_ffff_ffff * 0x10')
    assert_no_exits('0x10_0000 * 0x10_0000')
  end

  def test_disable_stats
    assert_in_out_err(%w[--yjit-stats --yjit-disable])
  end

  def test_odd_calls_to_attr_reader
    # Use of delegate from ActiveSupport use these kind of calls to getter methods.
    assert_compiles(<<~RUBY, result: [1, 1, 1], no_send_fallbacks: true)
      class One
        attr_reader :one
        def initialize
          @one = 1
        end
      end

      def calls(obj, empty, &)
        [obj.one(*empty), obj.one(&), obj.one(*empty, &)]
      end

      calls(One.new, [])
    RUBY
  end

  def test_kwrest
    assert_compiles(<<~RUBY, result: true, no_send_fallbacks: true)
      def req_rest(r1:, **kwrest) = [r1, kwrest]
      def opt_rest(r1: 1.succ, **kwrest) = [r1, kwrest]
      def kwrest(**kwrest) = kwrest

      def calls
        [
          [1, {}] == req_rest(r1: 1),
          [1, {:r2=>2, :r3=>3}] == req_rest(r1: 1, r2: 2, r3: 3),
          [1, {:r2=>2, :r3=>3}] == req_rest(r2: 2, r1:1, r3: 3),
          [1, {:r2=>2, :r3=>3}] == req_rest(r2: 2, r3: 3, r1: 1),

          [2, {}] == opt_rest,
          [2, { r2: 2, r3: 3 }] == opt_rest(r2: 2, r3: 3),
          [0, { r2: 2, r3: 3 }] == opt_rest(r1: 0, r3: 3, r2: 2),
          [0, { r2: 2, r3: 3 }] == opt_rest(r2: 2, r1: 0, r3: 3),
          [1, { r2: 2, r3: 3 }] == opt_rest(r2: 2, r3: 3, r1: 1),

          {} == kwrest,
          { r0: 88, r1: 99 } == kwrest(r0: 88, r1: 99),
        ]
      end

      calls.all?
    RUBY
  end

  def test_send_polymorphic_method_name
    assert_compiles(<<~'RUBY', result: %i[ok ok], no_send_fallbacks: true)
      mid = "dynamic_mid_#{rand(100..200)}"
      mid_dsym = mid.to_sym

      define_method(mid) { :ok }

      define_method(:send_site) { send(_1) }

      [send_site(mid), send_site(mid_dsym)]
    RUBY
  end

  def test_many_keywords
    # More keyword parameters than fit in the packed parameter word.
    assert_compiles(<<~'RUBY', exits: :any, result: [[127, {}], [127, {x: 1}], [255, 2], [:o, :x]])
      eval("def req(#{Array.new(128) {|i| "r#{i}:" }.join(", ")}, **kw) = [r127, kw]")
      eval("def opt(#{Array.new(256) {|i| "o#{i}: #{i}" }.join(", ")}, o256: 1.succ) = [o255, o256]")
      def use(kw) = [req(**kw), req(**kw, x: 1), opt, opt(o255: :o, o256: :x)]

      use(Array.new(128) {|i| [:"r#{i}", i] }.to_h)
    RUBY
  end

  def test_kw_splat_nil
    assert_compiles(<<~'RUBY', result: %i[ok ok], no_send_fallbacks: true)
      def id(x) = x
      def kw_fw(arg, **) = id(arg, **)
      def use = [kw_fw(:ok), :ok.itself(**nil)]

      use
    RUBY
  end

  def test_empty_splat
    assert_compiles(<<~'RUBY', result: :ok, no_send_fallbacks: true)
      def foo = :ok
      def use(empty) = foo(*empty)

      use([])
    RUBY
  end

  def test_cfunc_splat_mixed_with_positional_args
    # [Bug #22785]
    # The SysV x86-64 ABI passes 6 integer arguments in registers and AAPCS64
    # passes 8. Cover C methods up to arity 8.
    assert_cfunc_splat_mixed_with_positional_args(0..5, no_send_fallbacks: true)
    assert_cfunc_splat_mixed_with_positional_args(6..8, no_send_fallbacks: false)
  end

  private def assert_cfunc_splat_mixed_with_positional_args(arities, no_send_fallbacks:)
    defs = []
    calls = []
    expected = []
    arities.each do |arity|
      args = (1..arity).to_a
      (0..arity).each do |positional|
        # Use a parameter for the array so compile.c can't fold the splat away.
        head, tail = args.take(positional), args.drop(positional)
        defs << "def splat_last_#{arity}_#{positional}(rest) = " \
          "Bug::Method.cfunc_arity#{arity}(#{[*head, "*rest"].join(", ")})"
        calls << "splat_last_#{arity}_#{positional}(#{tail.inspect})"

        head, tail = args.take(arity - positional), args.drop(arity - positional)
        defs << "def splat_first_#{arity}_#{positional}(rest) = " \
          "Bug::Method.cfunc_arity#{arity}(#{["*rest", *tail].join(", ")})"
        calls << "splat_first_#{arity}_#{positional}(#{head.inspect})"

        expected << args << args
      end
    end

    # Define methods before the require because defining Bug::Method
    # invalidates the code right after the require.
    assert_compiles(<<~RUBY, insns: %i[opt_send_without_block], result: expected, no_send_fallbacks:)
      #{defs.join("\n")}

      require "-test-/method"

      [
        #{calls.join(",\n")}
      ]
    RUBY
  end

  def test_cfunc_splat_with_too_many_positional_args
    # [Bug #22785]
    # More positional arguments than the arity is an ArgumentError even when
    # the splat is empty.
    assert_compiles(<<~'RUBY', result: [ArgumentError] * 3)
      def splat_0(rest) = Bug::Method.cfunc_arity0(1, *rest)
      def splat_1(rest) = Bug::Method.cfunc_arity1(1, 2, *rest)
      def splat_5(rest) = Bug::Method.cfunc_arity5(1, 2, 3, 4, 5, 6, *rest)

      require "-test-/method"

      [:splat_0, :splat_1, :splat_5].map do |name|
        send(name, [])
      rescue ArgumentError => e
        e.class
      end
    RUBY
  end

  def test_cfunc_splat_with_wrong_length
    assert_compiles(<<~'RUBY', result: [ArgumentError] * 4 + [[1, 2, 3]] * 2, exits: { opt_send_without_block: 4 }, no_send_fallbacks: true)
      def splat_last(rest) = Bug::Method.cfunc_arity3(1, *rest)
      def splat_first(rest) = Bug::Method.cfunc_arity3(*rest, 3)

      require "-test-/method"

      def error_class
        yield
      rescue ArgumentError => e
        e.class
      end

      [
        error_class { splat_last([2]) },
        error_class { splat_last([2, 3, 4]) },
        error_class { splat_first([1]) },
        error_class { splat_first([0, 1, 2]) },
        splat_last([2, 3]),
        splat_first([1, 2]),
      ]
    RUBY
  end

  def test_cfunc_splat_at_vm_stack_limit
    # A splat into a variadic C function right below the VM stack limit must
    # side-exit and raise SystemStackError instead of writing the array over
    # the control frames.
    assert_separately(["--yjit", "--yjit-call-threshold=1"], <<~'RUBY')
      class SplatArray < Array
        def rec(depth, args) = depth == 0 ? push(*args) : rec(depth - 1, args)
      end
      ary = SplatArray.new
      overflows = ->(depth) do
        ary.rec(depth, [])
        false
      rescue SystemStackError
        true
      end

      # Find the depth at which the recursion itself overflows the VM stack
      hi = 1
      hi *= 2 until overflows[hi]
      lo = hi / 2
      while hi - lo > 1
        mid = (lo + hi) / 2
        overflows[mid] ? hi = mid : lo = mid
      end

      # Splat the largest array that stays on the stack at every depth near the limit
      raised = false
      args = Array.new(126, nil)
      (hi - 100).upto(hi + 10) do |depth|
        ary.rec(depth, args)
      rescue SystemStackError
        raised = true
      end
      assert_true(raised)
    RUBY
  end

  def test_byteslice_sp_invalidation
    assert_compiles(<<~'RUBY', result: 'ok', no_send_fallbacks: true)
      "okng".itself.byteslice(0, 2)
    RUBY
  end

  def test_leaf_builtin
    assert_compiles(code_gc_helpers + <<~'RUBY', exits: :any, result: 1)
      before = RubyVM::YJIT.runtime_stats[:num_send_iseq_leaf]
      return 1 if before.nil?

      def entry = self.class
      entry

      after = RubyVM::YJIT.runtime_stats[:num_send_iseq_leaf]
      after - before
    RUBY
  end

  def test_runtime_stats_types
    assert_compiles(<<~'RUBY', exits: :any, result: true)
      def test = :ok
      3.times { test }

      stats = RubyVM::YJIT.runtime_stats
      return true unless stats[:all_stats]

      [
        stats[:object_shape_count].is_a?(Integer),
        stats[:ratio_in_yjit].nil? || stats[:ratio_in_yjit].is_a?(Float),
      ].all?
    RUBY
  end

  def test_runtime_stats_key_arg
    assert_compiles(<<~'RUBY', exits: :any, result: true)
      def test = :ok
      3.times { test }

      # Collect single stat.
      stat = RubyVM::YJIT.runtime_stats(:yjit_alloc_size)

      # Ensure this invocation had stats.
      return true unless RubyVM::YJIT.runtime_stats[:all_stats]

      stat > 0.0
    RUBY
  end

  def test_runtime_stats_arg_error
    assert_compiles(<<~'RUBY', exits: :any, result: true)
      begin
        RubyVM::YJIT.runtime_stats(Object.new)
        :no_error
      rescue TypeError => e
        e.message == "non-symbol given"
      end
    RUBY
  end

  def test_runtime_stats_unknown_key
    assert_compiles(<<~'RUBY', exits: :any, result: true)
      def test = :ok
      3.times { test }

      RubyVM::YJIT.runtime_stats(:some_key_unlikely_to_exist).nil?
    RUBY
  end

  def test_yjit_option_uses_array_each_in_ruby
    assert_separately(["--yjit"], <<~'RUBY')
      # Array#each should be implemented in Ruby for YJIT
      assert_equal "<internal:array>", Array.instance_method(:each).source_location.first

      # The backtrace, however, should not be `from <internal:array>:XX:in 'Array#each'`
      begin
        [nil].each { raise }
      rescue => e
        assert_equal "-:11:in 'Array#each'", e.backtrace[1]
      end
    RUBY
  end

  def test_yjit_enable_replaces_array_each
    pend "the with_jit hooks run in the master box [Bug #22306]" if defined?(Ruby::Box) && Ruby::Box.enabled?
    assert_separately([*("--disable=yjit" if RubyVM::YJIT.enabled?)], <<~'RUBY')
      # Array#each should be implemented in C for the interpreter
      assert_nil Array.instance_method(:each).source_location

      # The backtrace should not be `from <internal:array>:XX:in 'Array#each'`
      begin
        [nil].each { raise }
      rescue => e
        assert_equal "-:11:in 'Array#each'", e.backtrace[1]
      end

      RubyVM::YJIT.enable

      # Array#each should be implemented in Ruby for YJIT
      assert_equal "<internal:array>", Array.instance_method(:each).source_location.first

      # However, the backtrace should still not be `from <internal:array>:XX:in 'Array#each'`
      begin
        [nil].each { raise }
      rescue => e
        assert_equal "-:23:in 'Array#each'", e.backtrace[1]
      end
    RUBY
  end

  def test_yjit_enable_preserves_array_each_monkey_patch
    assert_separately([*("--disable=yjit" if RubyVM::YJIT.enabled?)], <<~'RUBY')
      # Array#each should be implemented in C initially
      assert_nil Array.instance_method(:each).source_location

      # Override Array#each
      $called = false
      Array.prepend(Module.new {
        def each
          $called = true
          super
        end
      })

      RubyVM::YJIT.enable

      # The monkey-patch should still be alive
      [].each {}
      assert_true $called

      # YJIT should not replace Array#each with the "<internal:array>" one
      assert_equal "-", Array.instance_method(:each).source_location.first
    RUBY
  end

  def test_yield_kwargs
    assert_compiles(<<~RUBY, result: 3, no_send_fallbacks: true)
      def req2kws = yield a: 1, b: 2

      req2kws { |a:, b:| a + b }
    RUBY
  end

  def test_proc_block_with_kwrest
    # When the bug was present this required --yjit-stats to trigger.
    assert_compiles(<<~RUBY, result: {extra: 5})
      def foo = bar(w: 1, x: 2, y: 3, z: 4, extra: 5, &proc { _1 })
      def bar(w:, x:, y:, z:, **kwrest) = yield kwrest

      GC.stress = true
      foo
      foo
    RUBY
  end

  def test_yjit_dump_insns
    # Testing that this undocumented debugging feature doesn't crash
    args = [
      '--yjit-call-threshold=1',
      '--yjit-dump-insns',
      '-e def foo(case:) = {case:}[:case]',
      '-e foo(case:0)',
    ]
    _out, _err, status = invoke_ruby(args, '', true, true)
    assert_not_predicate(status, :signaled?)
  end

  def test_yjit_prelude_kernel_prepend
    # Simulate what bundler/setup can do: prepend a module to Kernel during
    # the prelude via the BUNDLER_SETUP mechanism in rubygems.rb:
    #   require ENV["BUNDLER_SETUP"] if ENV["BUNDLER_SETUP"] && !defined?(Bundler)
    Tempfile.create(["kernel_prepend", ".rb"]) do |f|
      f.write("Kernel.prepend(Module.new)\n")
      f.flush
      assert_separately([{ "BUNDLER_SETUP" => f.path }, "--enable=gems", "--yjit"], "", ignore_stderr: true)
    end
  end

  def test_exceptional_entry_into_env_escaped_before_yjit_enablement
    threshold = 2
    assert_separately(["--disable-all", "--yjit-disable", "--yjit-call-threshold=#{threshold}"], <<~RUBY)
      def run
        @captured_env = ->{}
        RubyVM::YJIT.enable

        i = 0
        while i < #{threshold}
          next_i = i + 1
          from_break = tap { break i + 1 } # break from the block generates an exceptional entry
          assert_equal(from_break, next_i, '[Bug #21941]')
          i = next_i
        end
      end

      run
      assert_equal(#{threshold}, @captured_env.binding.local_variable_get(:i))
    RUBY
  end

  # Redefining dep frees the only block assuming Strings have no singleton class. That must not
  # leave behind the empty set that means a singleton class was seen, or the recompiled block
  # stops assuming and the later singleton class invalidates nothing.
  def test_freeing_last_no_singleton_class_block_allows_reassuming
    stats = assert_compiles(<<~'RUBY', result: ["bar", "bar", "foo"], exits: :any)
      def define_singleton(str, define)
        if define
          # Wrap a C method frame to avoid exiting JIT code on defineclass
          [nil].reverse_each do
            class << str
              def +(_) = "foo"
            end
          end
        end
        "bar"
      end

      def dep = nil

      def entry(define)
        str = ""
        ret = str + define_singleton(str, define)
        dep
        ret
      end

      result = [entry(false)]
      def dep = nil
      result << entry(false) << entry(true)
    RUBY
    assert_equal 1, stats[:invalidate_no_singleton_class]
  end

  # Invalidated blocks must not keep the method entries they assumed alive [Bug #22618]
  def test_invalidated_block_does_not_keep_method_entry
    assert_compiles(<<~RUBY, result: true, exits: :any)
      class Captured; end
      class Foo; end
      100.times do
        captured = Captured.new
        Foo.define_method(:bar) { 1 }
        Foo.new.bar
      end
      GC.start
      ObjectSpace.each_object(Captured).count < 10
    RUBY
  end

  def test_stack_temps_beyond_temp_regs
    assert_separately(%w[--yjit-call-threshold=1 --yjit-temp-regs=3], <<~RUBY)
      def foo(a) = [a, a, a, a]
      assert_equal([1, 1, 1, 1], foo(1))
    RUBY
  end

  def test_invalidate_after_failed_block_series
    assert_ruby_status(%w[--disable-all --yjit --yjit-call-threshold=2 --yjit-exec-mem-size=1], <<~'RUBY')
      class A; def m(esc) = esc ? 2 : 1; end
      class B; eval "def m(esc); a = b = 1; #{'b = a; a = b; ' * 2000}binding if esc; a; end"; end
      B.new.m(true)

      def call_site(o, esc)
        v = o.m(false)
        binding if esc
        v
      end

      call_site(A.new, false)
      call_site(A.new, false)

      i = 0
      eval "def f#{i += 1}(a) = a + 1; f#{i}(1); f#{i}(1)" while RubyVM::YJIT.runtime_stats[:code_region_size] < 1024 * 1024 - 32 * 1024

      call_site(B.new, false)
      call_site(A.new, true)
    RUBY
  end

  def test_invalidate_block_shrunk_by_fallthrough
    # [Bug #22617]
    # --yjit-stats masks this bug due to layout change.
    assert_ruby_status(%w[--disable-all --yjit-call-threshold=2], <<~RUBY)
      # This is a regression test; the following commentary
      # is about what happened on a buggy version on x86-64.
      A = 1

      def run(x, switch)
        binding if switch == :escape
        (if switch
           x #  true-arm: getlocal x; jump
         else
           x # false-arm: getlocal x
         end) + A       # opt_getconstant_path; opt_plus
      end

      3.times { run(1, true) }
      run(1, false)
      # At this point, we have for machine code:
      #            +--------------------------------------------+
      #            v                                            ^
      # true-arm   opt_getconstant_path  ...  leave  [false-arm jump]

      Object.send(:remove_const, :A)
      def Object.const_missing(_) = 2
      # The block for opt_getconstant_path was invalidated, and the false-arm
      # jump now targets a stub.

      run(1, false)
      # The false-arm jump shrunk to zero bytes because it sits where the write
      # cursor was when its stub was hit. The false-arm block is now too small
      # to house a jump for invalidation.

      run(1, :escape) # invalidate the false-arm block, inducing a panic

      raise "wrong result" unless run(1, false) == 3
    RUBY
  end

  def test_invlidation_relinking_after_hitting_empty_defer_stub
    # [Bug #22617]
    assert_compiles(<<~RUBY, result: [1, 1, 1, 2, 2, 2, 2], exits: {})
      class String
        def foo = 1
      end

      class Obj
        def to_s = "obj"
      end

      a = [Obj.new]

      def run(a) = a.join.foo

      # Array#join calls to_s, and we end up with the following code layout:
      #
      #     send-to-join  defer-compilation  Obj#to_s-body  send-to-foo
      #
      # At one point, delete_empty_defer_block() made a bookkeeping error
      # which prevented the proper relinking to `def foo = 2` below. The
      # test took a side-exit every iteration.

      results = []
      i = 0
      while i < 7
        if i == 3
          class String
            def foo = 2 # invalidates the block for `foo`
          end
        end
        results << run(a)
        i += 1
      end
      results
    RUBY
  end

  # make_singleton_class() only calls into YJIT once YJIT has assumed String instances have
  # no singleton class, so a singleton class made before that must not disable the assumption.
  def test_singleton_class_before_assumption_does_not_disable_it
    stats = assert_compiles(<<~RUBY, result: ["bar", "foo"], exits: :any)
      String.new("pre").singleton_class
      #{singleton_plus_helpers}
      [entry(false), entry(true)]
    RUBY
    assert_equal 1, stats[:invalidate_no_singleton_class]
  end

  # One singleton class clears jit_singleton_class_tracked, so it must invalidate every block
  # assuming no singleton class, or a later singleton class never invalidates entry2().
  def test_singleton_class_invalidation_covers_every_assuming_iseq
    stats = assert_compiles(<<~RUBY, result: ["bar", "bar", "foo", "foo"], exits: :any)
      #{singleton_plus_helpers}
      def entry2(define)
        str = ""
        str + define_singleton(str, define)
      end
      [entry(false), entry2(false), entry(true), entry2(true)]
    RUBY
    assert_equal 2, stats[:invalidate_no_singleton_class]
  end

  private

  # entry(false) compiles `str + ...` to rb_str_plus() without a class guard by assuming
  # Strings have no singleton class; entry(true) gives `str` a singleton class with its own #+.
  def singleton_plus_helpers
    <<~'RUBY'
      def define_singleton(str, define)
        if define
          # Wrap a C method frame to avoid exiting JIT code on defineclass
          [nil].reverse_each do
            class << str
              def +(_) = "foo"
            end
          end
        end
        "bar"
      end

      def entry(define)
        str = ""
        str + define_singleton(str, define)
      end
    RUBY
  end

  def code_gc_helpers
    <<~'RUBY'
      def compiles(&block)
        failures = RubyVM::YJIT.runtime_stats[:compilation_failure]
        block.call
        failures == RubyVM::YJIT.runtime_stats[:compilation_failure]
      end

      def compiled_iseq?
        count = RubyVM::YJIT.runtime_stats(:compiled_iseq_count)
        yield
        RubyVM::YJIT.runtime_stats(:compiled_iseq_count) > count
      end

      def add_pages(num_jits)
        pages = RubyVM::YJIT.runtime_stats[:live_page_count]
        num_jits.times { return false unless eval('compiles { nil.to_i }') }
        pages.nil? || pages < RubyVM::YJIT.runtime_stats[:live_page_count]
      end

      def compiles_for_ns(ns)
        target = RubyVM::YJIT.total_compile_time_ns + ns
        while RubyVM::YJIT.total_compile_time_ns < target
          return false unless eval('compiles { nil.to_i }')
        end
        true
      end
    RUBY
  end

  def assert_no_exits(script)
    assert_compiles(script)
  end

  ANY = Object.new
  def assert_compiles(
    test_script, insns: [],
    call_threshold: 1,
    stdout: nil,
    exits: {},
    result: ANY,
    frozen_string_literal: nil,
    mem_size: nil,
    code_gc: false,
    no_send_fallbacks: false,
    verify_ctx: false
  )
    # [Bug #22228] Run a major GC to collect objects registered during
    # initialization that would otherwise cause unexpected YJIT side
    # exits when GC.stress is enabled.
    run_gc = <<~RUBY
      GC.start
    RUBY

    reset_stats = <<~RUBY
      RubyVM::YJIT.runtime_stats
      RubyVM::YJIT.reset_stats!
    RUBY

    write_results = <<~RUBY
      stats = RubyVM::YJIT.runtime_stats

      def collect_insns(iseq)
        insns = RubyVM::YJIT.insns_compiled(iseq)
        iseq.each_child { |c| insns.concat collect_insns(c) }
        insns
      end

      iseq = RubyVM::InstructionSequence.of(_test_proc)
      File.binwrite ENV["YJIT_TEST_STATS"], Marshal.dump({
        result: #{result == ANY ? "nil" : "result"},
        stats: stats,
        insns: collect_insns(iseq),
        disasm: iseq.disasm
      })
    RUBY

    script = <<~RUBY
      #{"# frozen_string_literal: " + frozen_string_literal.to_s unless frozen_string_literal.nil?}
      _test_proc = -> {
        #{test_script}
      }
      #{run_gc}
      #{reset_stats}
      result = _test_proc.call
      #{write_results}
    RUBY

    status, out, err, stats = eval_with_jit(script, call_threshold:, mem_size:, code_gc:, verify_ctx:)

    assert status.success?, "exited with status #{status.to_i}, stderr:\n#{err}"

    assert_equal stdout.chomp, out.chomp if stdout

    unless ANY.equal?(result)
      assert_equal result, stats[:result]
    end

    runtime_stats = stats[:stats]
    insns_compiled = stats[:insns]
    disasm = stats[:disasm]

    # Check that exit counts are as expected
    # Full stats are only available when --enable-yjit=dev
    if runtime_stats[:all_stats]
      recorded_exits = runtime_stats.select { |k, v| k.to_s.start_with?("exit_") }
      recorded_exits = recorded_exits.reject { |k, v| v == 0 }

      recorded_exits.transform_keys! { |k| k.to_s.gsub("exit_", "").to_sym }
      # Exits can be specified as a hash of stat-name symbol to integer for exact exits.
      # or stat-name symbol to range if the number of side exits might vary (e.g. write
      # barriers, cache misses.)
      if exits != :any &&
        exits != recorded_exits &&
        (exits.keys != recorded_exits.keys || !exits.all? { |k, v| v === recorded_exits[k] }) # triple-equal checks range membership or integer equality
        stats_reasons = StringIO.new
        ::RubyVM::YJIT.send(:_print_stats_reasons, runtime_stats, stats_reasons)
        stats_reasons = stats_reasons.string
        flunk <<~EOM
          Expected #{exits.empty? ? "no" : exits.inspect} exits, but got:
          #{recorded_exits.inspect}
          Reasons:
          #{stats_reasons}
        EOM
      end
    end

    if no_send_fallbacks
      assert_equal(0, runtime_stats[:num_send_dynamic], "Expected no use of fallback implementation")
    end

    # Only available when --enable-yjit=dev
    if runtime_stats[:all_stats]
      missed_insns = insns.dup

      insns_compiled.each do |op|
        if missed_insns.include?(op)
          # This instruction was compiled
          missed_insns.delete(op)
        end
      end

      unless missed_insns.empty?
        flunk "Expected to compile instructions #{missed_insns.join(", ")} but didn't.\niseq:\n#{disasm}"
      end
    end

    runtime_stats
  end

  def script_shell_encode(s)
    # We can't pass utf-8-encoded characters directly in a shell arg. But we can use Ruby \u constants.
    s.chars.map { |c| c.ascii_only? ? c : "\\u%x" % c.codepoints[0] }.join
  end

  def eval_with_jit(
    script, call_threshold: 1, timeout: 1000, mem_size: nil, code_gc: false, verify_ctx: false
  )
    args = [
      "--disable-gems",
      "--yjit-call-threshold=#{call_threshold}",
      "--yjit-stats=quiet"
    ]
    args << "--yjit-exec-mem-size=#{mem_size}" if mem_size
    args << "--yjit-code-gc" if code_gc
    args << "--yjit-verify-ctx" if verify_ctx
    args << "-e" << script_shell_encode(script)
    # Not through fd 3, which spawn cannot pass on Windows
    Dir.mktmpdir("yjit-stats") do |dir|
      stats_path = File.join(dir, "stats")
      out, err, status = invoke_ruby([{"YJIT_TEST_STATS" => stats_path}, *args], '', true, true, timeout: timeout)
      stats = File.size?(stats_path) ? Marshal.load(File.binread(stats_path)) : ''
      [status, out, err, stats]
    end
  end

  # A wrapper of EnvUtil.invoke_ruby that uses RbConfig.ruby instead of EnvUtil.ruby
  # that might use a wrong Ruby depending on your environment.
  def invoke_ruby(*args, **kwargs)
    EnvUtil.invoke_ruby(*args, rubybin: RbConfig.ruby, **kwargs)
  end
end
