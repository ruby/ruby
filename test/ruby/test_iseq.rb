require 'test/unit'
require 'tempfile'
require 'tmpdir'

class TestISeq < Test::Unit::TestCase
  ISeq = RubyVM::InstructionSequence

  def test_no_linenum
    bug5894 = '[ruby-dev:45130]'
    assert_normal_exit('p RubyVM::InstructionSequence.compile("1", "mac", "", 0).to_a', bug5894)
  end

  def compile(src, line = nil, opt = nil)
    unless line
      line = caller_locations(1).first.lineno
    end
    EnvUtil.suppress_warning do
      ISeq.new(src, __FILE__, __FILE__, line, opt)
    end
  end

  def lines src, lines = nil
    body = compile(src, lines).to_a[13]
    body.find_all{|e| e.kind_of? Integer}
  end

  def test_allocate
    assert_raise(TypeError) {ISeq.allocate}
  end

  def test_to_a_lines
    assert_equal [__LINE__+1, __LINE__+2, __LINE__+4], lines(<<-EOS, __LINE__+1)
    p __LINE__ # 1
    p __LINE__ # 2
               # 3
    p __LINE__ # 4
    EOS

    assert_equal [__LINE__+2, __LINE__+4], lines(<<-EOS, __LINE__+1)
               # 1
    p __LINE__ # 2
               # 3
    p __LINE__ # 4
               # 5
    EOS

    assert_equal [__LINE__+3, __LINE__+4, __LINE__+7, __LINE__+9], lines(<<~EOS, __LINE__+1)
    1 # should be optimized out
    2 # should be optimized out
    p __LINE__ # 3
    p __LINE__ # 4
    5 # should be optimized out
    6 # should be optimized out
    p __LINE__ # 7
    8 # should be optimized out
    9
    EOS
  end

  def large_lineno_iseq(first_lineno)
    ISeq.compile(<<~RUBY, "lines.rb", "lines.rb", first_lineno)
      o = Object.new
      def o.m(x)
        x.foo
      end
      [1].each { |y|
        o.m(y)
      }
    RUBY
  end

  def large_lineno_backtrace(first_lineno)
    large_lineno_iseq(first_lineno).eval
    nil
  rescue NoMethodError => e
    e.backtrace_locations.first(3).map(&:lineno)
  end

  def large_lineno_events(first_lineno)
    iseq = large_lineno_iseq(first_lineno)
    lines = []
    TracePoint.new(:line) { |tp| lines << tp.lineno if tp.path == "lines.rb" }.enable do
      iseq.eval rescue nil
    end
    lines
  end

  def large_lineno_round_trip(first_lineno)
    iseq = large_lineno_iseq(first_lineno)
    [iseq.to_a, ISeq.load_from_binary(iseq_to_binary(iseq)).to_a]
  end

  def test_large_line_numbers
    # [Misc #20488]
    max = 2**31 - 10
    min = -(2**31) + 10

    assert_equal [3, 6, 5], large_lineno_backtrace(1)
    assert_equal [max + 2, max + 5, max + 4], large_lineno_backtrace(max)
    assert_equal [min + 2, min + 5, min + 4], large_lineno_backtrace(min)

    assert_equal [1, 2, 5, 6, 3], large_lineno_events(1)
    assert_equal [max, max + 1, max + 4, max + 5, max + 2], large_lineno_events(max)
    assert_equal [min, min + 1, min + 4, min + 5, min + 2], large_lineno_events(min)

    assert_equal(*large_lineno_round_trip(1))
    assert_equal(*large_lineno_round_trip(max))
    assert_equal(*large_lineno_round_trip(min))
  end

  def test_large_column_numbers
    col = 2**16 + 10
    pad = " " * col
    iseq = ISeq.compile(<<~RUBY, "columns.rb")
      o = Object.new
      #{pad}def o.m(x) = x
      #{pad}[o.method(:m), proc { |y| y }]
    RUBY
    m, pr = iseq.eval

    assert_equal [2, col, 2, col + 14], m.source_range.then { [_1.start_line, _1.start_column, _1.end_line, _1.end_column] }
    assert_equal [3, col + 20, 3, col + 29], pr.source_range.then { [_1.start_line, _1.start_column, _1.end_line, _1.end_column] }

    codelocs = []
    iseq.each_child { codelocs << _1.to_a[4][:code_location] }
    assert_equal [[2, col, 2, col + 14], [3, col + 20, 3, col + 29]], codelocs

    assert_equal iseq.to_a, ISeq.load_from_binary(iseq_to_binary(iseq)).to_a
  end

  def test_unsupported_type
    ary = compile("p").to_a
    ary[9] = :foobar
    assert_raise_with_message(TypeError, /:foobar/) {ISeq.load(ary)}
  end if defined?(RubyVM::InstructionSequence.load)

  def test_loaded_cdhash_mark
    iseq = compile(<<-'end;', __LINE__+1)
      def bug(kw)
        case kw
        when "false" then false
        when "true"  then true
        when "nil"   then nil
        else raise("unhandled argument: #{kw.inspect}")
        end
      end
    end;
    assert_separately([], <<-"end;")
      iseq = #{iseq.to_a.inspect}
      RubyVM::InstructionSequence.load(iseq).eval
      assert_equal(false, bug("false"))
      GC.start
      assert_equal(false, bug("false"))
    end;
  end if defined?(RubyVM::InstructionSequence.load)

  def test_cdhash_after_roundtrip
    # CDHASH was not built properly when loading from binary and
    # was causing opt_case_dispatch to clobber its stack canary
    # for its "leaf" instruction attribute.
    iseq = compile(<<~EOF, __LINE__+1)
      case Class.new(String).new("foo")
      when "foo"
        42
      end
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_forwardable
    iseq = compile(<<~EOF, __LINE__+1)
      Class.new {
        def bar(a, b); a + b; end
        def foo(...); bar(...); end
      }
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval.new.foo(40, 2))
  end

  def test_super_with_block
    iseq = compile(<<~EOF, __LINE__+1)
      def (Object.new).touch(*) # :nodoc:
        foo { super }
      end
      42
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_super_with_block_hash_0
    iseq = compile(<<~EOF, __LINE__+1)
      # [Bug #18250] `req` specifically cause `Assertion failed: (key != 0), function hash_table_raw_insert`
      def (Object.new).touch(req, *)
        foo { super }
      end
      42
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_super_with_block_and_kwrest
    iseq = compile(<<~EOF, __LINE__+1)
      def (Object.new).touch(**) # :nodoc:
        foo { super }
      end
      42
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_lambda_with_ractor_roundtrip
    iseq = compile(<<~EOF, __LINE__+1)
      x = 42
      y = Ractor.shareable_lambda{x}
      y.call
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_super_with_anonymous_block
    iseq = compile(<<~EOF, __LINE__+1)
      def (Object.new).touch(&) # :nodoc:
        foo { super }
      end
      42
    EOF
    assert_equal(42, ISeq.load_from_binary(iseq_to_binary(iseq)).eval)
  end

  def test_ractor_unshareable_outer_variable
    name = "\u{2603 26a1}"
    assert_raise_with_message(Ractor::IsolationError, /\(#{name}\)/) do
      eval("#{name} = nil; Ractor.shareable_proc{#{name} = nil}")
    end

    assert_raise_with_message(Ractor::IsolationError, /\'#{name}\'/) do
      eval("#{name} = []; Ractor.shareable_proc{#{name}}")
    end

    obj = Object.new
    def obj.foo(*) Ractor.shareable_proc{super} end
    assert_raise_with_message(Ractor::IsolationError, /cannot make a shareable Proc because it can refer to an unshareable instance of Array/) do
      obj.foo(*[])
    end
  end

  def test_ractor_shareable_value_frozen_core
    iseq = RubyVM::InstructionSequence.compile(<<~'RUBY')
      # shareable_constant_value: literal
      REGEX = /#{}/ # [Bug #20569]
    RUBY
    assert_include iseq_to_binary(iseq), "REGEX".b
  end

  def test_disasm_encoding
    src = +"\u{3042} = 1; \u{3042}; \u{3043}"
    asm = compile(src).disasm
    assert_equal(src.encoding, asm.encoding)
    assert_predicate(asm, :valid_encoding?)
    src.encode!(Encoding::Shift_JIS)
    asm = compile(src).disasm
    assert_equal(src.encoding, asm.encoding)
    assert_predicate(asm, :valid_encoding?)

    obj = Object.new
    name = "\u{2603 26a1}"
    obj.instance_eval("def #{name}; tap {}; end")
    assert_include(RubyVM::InstructionSequence.of(obj.method(name)).disasm, name)
  end

  def test_disasm_with_tracepoint
    iseq = compile("a = 1; a")
    TracePoint.new(:line) {}.enable(target: iseq) do
      assert_not_include(iseq.disasm, "trace_")
    end
  end

  def test_compile_file_encoding
    Tempfile.create(%w"test_iseq .rb") do |f|
      f.puts "{ '\u00de' => 'Th', '\u00df' => 'ss', '\u00e0' => 'a' }"
      f.close

      EnvUtil.with_default_external(Encoding::US_ASCII) do
        assert_warn('') {
          load f.path
        }
        assert_nothing_raised(SyntaxError) {
          RubyVM::InstructionSequence.compile_file(f.path)
        }
      end
    end
  end

  def test_compile_file_options
    Tempfile.create(%w"test_iseq .rb") do |f|
      f.puts('_ = "test"')
      f.close
      iseq = RubyVM::InstructionSequence.compile_file(f.path, { frozen_string_literal: false })
      refute_predicate iseq.eval, :frozen?

      iseq = RubyVM::InstructionSequence.compile_file(f.path, { frozen_string_literal: true })
      assert_predicate iseq.eval, :frozen?
    end
  end

  def test_compile_options
    iseq = RubyVM::InstructionSequence.compile("'test'", nil, nil, nil, { frozen_string_literal: false })
    refute_predicate iseq.eval, :frozen?

    iseq = RubyVM::InstructionSequence.compile("'test'", nil, nil, nil, { frozen_string_literal: true })
    assert_predicate iseq.eval, :frozen?
  end

  def test_frozen_string_literal_compile_options_override_default
    Tempfile.create(%w[test_iseq .rb]) do |file|
      file.write('"test"')
      file.flush

      original_options = RubyVM::InstructionSequence.compile_option
      begin
        [[false, true], [true, false]].each do |default, override|
          RubyVM::InstructionSequence.compile_option = { frozen_string_literal: default }
          options = { frozen_string_literal: override }

          iseq = RubyVM::InstructionSequence.compile_prism('"test"')
          assert_equal default, iseq.eval.frozen?

          iseq = RubyVM::InstructionSequence.compile_prism('"test"', nil, nil, nil, options)
          assert_equal override, iseq.eval.frozen?

          iseq = RubyVM::InstructionSequence.compile_file_prism(file.path)
          assert_equal default, iseq.eval.frozen?

          iseq = RubyVM::InstructionSequence.compile_file_prism(file.path, options)
          assert_equal override, iseq.eval.frozen?
        end
      ensure
        RubyVM::InstructionSequence.compile_option = false
        RubyVM::InstructionSequence.compile_option = original_options
      end
    end
  end

  LINE_BEFORE_METHOD = __LINE__
  def method_test_line_trace

    _a = 1

    _b = 2

  end

  def test_line_trace
    iseq = compile(<<~EOF, __LINE__+1)
      a = 1
      b = 2
      c = 3
      # d = 4
      e = 5
      # f = 6
      g = 7
    EOF

    assert_equal([1, 2, 3, 5, 7], iseq.line_trace_all)
    iseq.line_trace_specify(1, true) # line 2
    iseq.line_trace_specify(3, true) # line 5

    result = []
    TracePoint.new(:specified_line){|tp|
      result << tp.lineno
    }.enable{
      iseq.eval
    }
    assert_equal([2, 5], result)

    iseq = ISeq.of(self.class.instance_method(:method_test_line_trace))
    assert_equal([LINE_BEFORE_METHOD + 3, LINE_BEFORE_METHOD + 5], iseq.line_trace_all)
  end if false # TODO: now, it is only for C APIs.

  LINE_OF_HERE = __LINE__
  def test_location
    iseq = ISeq.of(method(:test_location))

    assert_equal(__FILE__, iseq.path)
    assert_match(/#{__FILE__}/, iseq.absolute_path)
    assert_equal("test_location", iseq.label)
    assert_equal("test_location", iseq.base_label)
    assert_equal(LINE_OF_HERE+1, iseq.first_lineno)

    line = __LINE__
    iseq = ISeq.of(Proc.new{})
    assert_equal(__FILE__, iseq.path)
    assert_match(/#{__FILE__}/, iseq.absolute_path)
    assert_equal("test_location", iseq.base_label)
    assert_equal("block in test_location", iseq.label)
    assert_equal(line+1, iseq.first_lineno)
  end

  def test_location_override
    source = '[__FILE__, __dir__]'
    assert_equal iseq_eval(source, "original", "/original-realpath/file.rb"), load_iseq_eval(source, "original", "/original-realpath/file.rb")
    assert_equal iseq_eval(source, "override"), load_iseq_eval(source, "override")
    assert_equal iseq_eval(source), load_iseq_eval(source)

    source = <<~'RUBY'
      # shareable_constant_value: literal
      [__FILE__]
    RUBY

    assert_equal iseq_eval(source, "original", "/original-realpath/file.rb"), load_iseq_eval(source, "original", "/original-realpath/file.rb")
    assert_equal iseq_eval(source, "override"), load_iseq_eval(source, "override")
    assert_equal iseq_eval(source), load_iseq_eval(source)
  end

  def test_location_override_nested
    source = <<~'RUBY'
      o = Object.new
      def o.m = [__FILE__, __dir__, caller_locations(0, 1)[0].path]
      o.m + proc { [__FILE__, __dir__] }.call
    RUBY
    assert_equal iseq_eval(source, "/override/file.rb"), load_iseq_eval(source, "/override/file.rb")
  end

  def test_constant_cache_dedup
    references = ['Foo', '::Foo', 'Foo::Bar', '::Foo::Bar']

    repeat = 4
    src = "[#{(references * repeat).join(', ')}]"
    iseq = ISeq.compile(src)
    ic_indexes = iseq.disasm.scan(/ <ic:(\d+) /).map { |m| Integer(m.first) }
    assert_equal [0, 1, 2, 3] * repeat, ic_indexes

    iseq = ISeq.load_from_binary(iseq_to_binary(iseq))
    ic_indexes = iseq.disasm.scan(/ <ic:(\d+) /).map { |m| Integer(m.first) }
    assert_equal [0, 1, 2, 3] * repeat, ic_indexes

    repeat = 16
    src = "[#{(references * repeat).join(', ')}]"
    iseq = ISeq.compile(src)
    ic_indexes = iseq.disasm.scan(/ <ic:(\d+) /).map { |m| Integer(m.first) }
    assert_equal [0, 1, 2, 3] * repeat, ic_indexes

    iseq = ISeq.load_from_binary(iseq_to_binary(iseq))
    ic_indexes = iseq.disasm.scan(/ <ic:(\d+) /).map { |m| Integer(m.first) }
    assert_equal [0, 1, 2, 3] * repeat, ic_indexes
  end

  def test_constant_cache_registers_again_after_clear
    assert_separately([], <<~'RUBY')
      module CCA1; module Mid; Leaf = :a1; end; end
      module CCA2; module Mid; Leaf = :a2; end; end
      CCNs = CCA1
      def cc_leaf = CCNs::Mid::Leaf

      assert_equal :a1, cc_leaf
      Object.send(:remove_const, :CCNs)
      CCNs = CCA2
      assert_equal :a2, cc_leaf

      # The clear above dropped the IC from the CCNs set only; each segment must still invalidate it.
      before = RubyVM.stat(:constant_cache_invalidations)
      CCA2::Mid.send(:remove_const, :Leaf)
      CCA2::Mid.const_set(:Leaf, :leaf)
      assert_equal :leaf, cc_leaf
      CCA2.send(:remove_const, :Mid)
      CCA2.const_set(:Mid, Module.new.tap { _1.const_set(:Leaf, :mid) })
      assert_equal :mid, cc_leaf
      Object.send(:remove_const, :CCNs)
      CCNs = CCA1
      assert_equal :a1, cc_leaf

      # A cleared IC is no longer walked until it fills again.
      walked = RubyVM.stat(:constant_cache_invalidations)
      CCA1::Mid.send(:remove_const, :Leaf)
      CCA1::Mid.const_set(:Leaf, :again)
      CCA1::Mid.send(:remove_const, :Leaf)
      CCA1::Mid.const_set(:Leaf, :again2)
      assert_equal walked + 1, RubyVM.stat(:constant_cache_invalidations)
      assert_equal :again2, cc_leaf
      assert_operator before, :<, walked
    RUBY
  end

  def test_constant_cache_single_ic
    assert_separately([], <<~'RUBY')
      module CCS; V = 1; end
      def ccs_one = CCS::V
      assert_equal 1, ccs_one
      before = RubyVM.stat(:constant_cache_invalidations)
      CCS.send(:remove_const, :V)
      CCS.const_set(:V, 2)
      assert_equal before + 1, RubyVM.stat(:constant_cache_invalidations)
      assert_equal 2, ccs_one

      def ccs_two = CCS::V
      assert_equal [2, 2], [ccs_one, ccs_two]
      before = RubyVM.stat(:constant_cache_invalidations)
      CCS.send(:remove_const, :V)
      CCS.const_set(:V, 3)
      assert_equal before + 2, RubyVM.stat(:constant_cache_invalidations)
      assert_equal [3, 3], [ccs_one, ccs_two]

      # Freeing the iseq of a name's only IC removes the name.
      names = 100.times.map { :"CCSFree#{_1}" }
      names.each { Object.const_set(_1, 1) }
      names.each { RubyVM::InstructionSequence.compile(_1.to_s).eval }
      GC.start
      before = RubyVM.stat(:constant_cache_invalidations)
      names.each { Object.send(:remove_const, _1) }
      assert_operator RubyVM.stat(:constant_cache_invalidations) - before, :<, 50
    RUBY
  end

  def iseq_eval(source, ...)
    iseq = ISeq.compile(source, ...)
    iseq.eval
  end

  def load_iseq_eval(source, ...)
    binary = iseq_to_binary(ISeq.compile(source))
    iseq = ISeq.load_from_binary(binary, ...)
    iseq.eval
  end

  def test_long_class_name_label
    name = "C" + "a" * 2_000_000
    iseq = Thread.new { compile("class #{name}; end; module #{name}; end") }.value
    labels = []
    iseq.each_child { |child| labels << child.label }
    assert_equal(["<class:#{name}>", "<module:#{name}>"], labels)
  end

  def test_label_fstring
    c = Class.new{ def foobar() end }

    a, b = eval("# encoding: us-ascii\n'foobar'.freeze"),
           ISeq.of(c.instance_method(:foobar)).label
    assert_same a, b
  end

  def test_disable_opt
    src = "a['foo'] = a['bar']; 'a'.freeze"
    body= compile(src, __LINE__, false).to_a[13]
    body.each{|insn|
      next unless Array === insn
      op = insn.first
      assert(!op.to_s.match(/^opt_/), "#{op}")
    }
  end

  def test_invalid_source
    bug11159 = '[ruby-core:69219] [Bug #11159]'
    assert_raise(TypeError, bug11159) {compile(nil)}
    assert_raise(TypeError, bug11159) {compile(:foo)}
    assert_raise(TypeError, bug11159) {compile(1)}
  end

  def test_invalid_source_no_memory_leak
    # [Bug #21394]
    assert_no_memory_leak(["-rtempfile"], "#{<<-"begin;"}", "#{<<-'end;'}", rss: true, samples: 2..100)
      code = proc do |t|
        RubyVM::InstructionSequence.new(nil)
      rescue TypeError
      else
        raise "TypeError was not raised during RubyVM::InstructionSequence.new"
      end

    begin;
      10_000.times(&code)
    end;

    # [Bug #21394]
    # RubyVM::InstructionSequence.new calls rb_io_path, which dups the string
    # and can leak memory if the dup raises
    assert_no_memory_leak(["-rtempfile"], "#{<<-"begin;"}", "#{<<-'end;'}", rss: true)
      MyError = Class.new(StandardError)
      String.prepend(Module.new do
        def initialize_dup(_)
          if $raise_on_dup
            raise MyError
          else
            super
          end
        end
      end)

      code = proc do |t|
        Tempfile.create do |f|
          $raise_on_dup = true
          t.times do
            RubyVM::InstructionSequence.new(f)
          rescue MyError
          else
            raise "MyError was not raised during RubyVM::InstructionSequence.new"
          end
        ensure
          $raise_on_dup = false
        end
      end

      code.call(100)
    begin;
      code.call(1_000_000)
    end;
  end

  def test_frozen_string_literal_compile_option
    $f = 'f'
    line = __LINE__ + 2
    code = <<-'EOS'
    ['foo', 'foo', "#{$f}foo", "#{'foo'}"]
    EOS
    s1, s2, s3, s4 = compile(code, line, {frozen_string_literal: true}).eval
    assert_predicate(s1, :frozen?)
    assert_predicate(s2, :frozen?)
    assert_not_predicate(s3, :frozen?)
    assert_not_predicate(s4, :frozen?)
  end

  def test_frozen_string_literal_compile_option_file
    Tempfile.create(%w[fsl .rb]) do |f|
      f.write("['foo', 'foo', \"\#{$f}foo\", \"\#{'foo'}\"]\n")
      f.flush
      $f = 'f'
      s1, s2, s3, s4 = RubyVM::InstructionSequence
        .compile_file(f.path, frozen_string_literal: true).eval
      assert_predicate(s1, :frozen?)
      assert_predicate(s2, :frozen?)
      assert_not_predicate(s3, :frozen?)
      assert_not_predicate(s4, :frozen?)
    end
  end

  # Safe call chain is not optimized when Coverage is running.
  # So we can test it only when Coverage is not running.
  def test_safe_call_chain
    src = "a&.a&.a&.a&.a&.a"
    body = compile(src, __LINE__, {peephole_optimization: true}).to_a[13]
    labels = body.select {|op, arg| op == :branchnil}.map {|op, arg| arg}
    assert_equal(1, labels.uniq.size)
  end if (!defined?(Coverage) || !Coverage.running?)

  def test_freed_class_body_ancestor
    assert_separately([], <<-'end;', timeout: 30)
      eval <<-EOS, nil, "freed.rb", 1
        class FreedBody
          P = proc { [caller_locations(0, 1)[0].label, caller_locations(0, 1)[0].base_label] }
          N = proc { proc { caller_locations(0, 1)[0].label }.call }
          E = proc { class_eval "def self.made = proc { caller_locations(0, 1)[0].label }.call"; made }
          B = proc { binding }
          module Inner
            Q = proc { (undefined_local rescue $!).local_variables }
          end
        end
      EOS
      4.times { GC.start(full_mark: true, immediate_sweep: true) }
      GC.compact if GC.respond_to?(:compact)
      GC.start

      assert_equal(["block in <class:FreedBody>", "<class:FreedBody>"], FreedBody::P.call)
      assert_equal("block (2 levels) in <class:FreedBody>", FreedBody::N.call)
      assert_equal("block in FreedBody.made", FreedBody::E.call)
      assert_equal("block (2 levels) in <class:FreedBody>",
                   FreedBody::B.call.eval("proc { caller_locations(0, 1)[0].label }").call)
      assert_equal(3, FreedBody::B.call.eval("1 + 2"))
      assert_equal([], FreedBody::Inner::Q.call)
    end;
  end

  def test_parent_iseq_mark
    assert_separately([], <<-'end;', timeout: 20)
      ->{
        ->{
          ->{
            eval <<-EOS
              class Segfault
                define_method :segfault do
                  x = nil
                  GC.disable
                  1000.times do |n|
                    n.times do
                      x = (foo rescue $!).local_variables
                    end
                    GC.start
                  end
                  x
                end
              end
            EOS
          }.call
        }.call
      }.call
      at_exit { assert_equal([:n, :x], Segfault.new.segfault.sort) }
    end;
  end

  def test_syntax_error_message
    feature11951 = '[Feature #11951]'

    src, line = <<-'end;', __LINE__+1
      def x@;end
      def y@;end
    end;
    e1 = e2 = nil
    m1 = EnvUtil.verbose_warning do
      e1 = assert_raise(SyntaxError) do
        eval(src, nil, __FILE__, line)
      end
    end
    m2 = EnvUtil.verbose_warning do
      e2 = assert_raise(SyntaxError) do
        ISeq.new(src, __FILE__, __FILE__, line)
      end
    end
    assert_equal([m1, e1.message], [m2, e2.message], feature11951)

    if e1.message.lines[0] == "#{__FILE__}:#{line}: syntax errors found\n"
      # Prism lays out the error messages in line with the source, so the
      # following assertions do not make sense in that context.
    else
      message = e1.message.each_line
      message.with_index(1) do |line, i|
        next if /^ / =~ line
        assert_send([line, :start_with?, __FILE__],
                    proc {message.map {|l, j| (i == j ? ">" : " ") + l}.join("")})
      end
    end
  end

  # [Bug #19173]
  def test_compile_error
    assert_raise SyntaxError do
      RubyVM::InstructionSequence.compile 'using Module.new; yield'
    end
  end

  def test_compile_file_error
    Tempfile.create(%w"test_iseq .rb") do |f|
      f.puts "end"
      f.close
      path = f.path
      assert_in_out_err(%W[- #{path}], "#{<<-"begin;"}\n#{<<-"end;"}", /unexpected 'end'/, [], success: true)
      begin;
        path = ARGV[0]
        begin
          RubyVM::InstructionSequence.compile_file(path)
        rescue SyntaxError => e
          puts e.message
        end
      end;
    end
  end

  def test_translate_by_object
    assert_separately([], <<-"end;")
      class Object
        def translate
        end
      end
      assert_equal(0, eval("0"))
    end;
  end

  def test_inspect
    %W[foo \u{30d1 30b9}].each do |name|
      assert_match(/@#{name}/, ISeq.compile("", name).inspect, name)
      m = ISeq.compile("class TestISeq::Inspect; def #{name}; end; instance_method(:#{name}); end").eval
      assert_match(/:#{name}@/, ISeq.of(m).inspect, name)
    end
  end

  def anon_star(*); end

  def test_anon_rest_param_in_disasm
    iseq = RubyVM::InstructionSequence.of(method(:anon_star))
    param_names = iseq.to_a[iseq.to_a.index(:method) + 1]
    assert_equal [:*], param_names
  end

  def anon_keyrest(**); end

  def test_anon_keyrest_param_in_disasm
    iseq = RubyVM::InstructionSequence.of(method(:anon_keyrest))
    param_names = iseq.to_a[iseq.to_a.index(:method) + 1]
    assert_equal [:**], param_names
  end

  def anon_block(&); end

  def test_anon_block_param_in_disasm
    iseq = RubyVM::InstructionSequence.of(method(:anon_block))
    param_names = iseq.to_a[iseq.to_a.index(:method) + 1]
    assert_equal [:&], param_names
  end

  def test_disasm_mandatory_only_overloaded
    disasm = RubyVM::InstructionSequence.disasm(Time.method(:at))
    assert_include disasm, "<builtin!time_s_at1/1>"
    assert_include disasm, "<builtin!time_s_at/4>"
  end

  def strip_lineno(source)
    source.gsub(/^.*?: /, "")
  end

  def sample_iseq
    ISeq.compile(strip_lineno(<<-EOS))
     1: class C
     2:   def foo
     3:     begin
     4:     rescue
     5:       p :rescue
     6:     ensure
     7:       p :ensure
     8:     end
     9:   end
    10:   def bar
    11:     1.times{
    12:       2.times{
    13:       }
    14:     }
    15:   end
    16: end
    17: class D < C
    18: end
    EOS
  end

  def test_each_child
    iseq = sample_iseq

    collect_iseq = lambda{|iseq|
      iseqs = []
      iseq.each_child{|child_iseq|
        iseqs << collect_iseq.call(child_iseq)
      }
      ["#{iseq.label}@#{iseq.first_lineno}", *iseqs.sort_by{|k, *| k}]
    }

    expected = ["<compiled>@1",
                  ["<class:C>@1",
                    ["bar@10", ["block in bar@11",
                            ["block (2 levels) in bar@12"]]],
                    ["foo@2", ["ensure in foo@7"],
                              ["rescue in foo@4"]]],
                  ["<class:D>@17"]]

    assert_equal expected, collect_iseq.call(iseq)
  end

  def test_trace_points
    collect_iseq = lambda{|iseq|
      iseqs = []
      iseq.each_child{|child_iseq|
        iseqs << collect_iseq.call(child_iseq)
      }
      [["#{iseq.label}@#{iseq.first_lineno}", iseq.trace_points], *iseqs.sort_by{|k, *| k}]
    }
    assert_equal [["<compiled>@1", [[1, :line],
                                    [17, :line]]],
                   [["<class:C>@1", [[1, :class],
                                     [2, :line],
                                     [10, :line],
                                     [16, :end]]],
                     [["bar@10", [[10, :call],
                                  [11, :line],
                                  [15, :return]]],
                         [["block in bar@11", [[11, :b_call],
                                               [12, :line],
                                               [14, :b_return]]],
                         [["block (2 levels) in bar@12", [[12, :b_call],
                                                          [13, :b_return]]]]]],
                      [["foo@2", [[2, :call],
                                  [4, :line],
                                  [7, :line],
                                  [9, :return]]],
                       [["ensure in foo@7", [[7, :line]]]],
                       [["rescue in foo@4", [[5, :line],
                                             [5, :rescue]]]]]],
                   [["<class:D>@17", [[17, :class],
                                      [18, :end]]]]], collect_iseq.call(sample_iseq)
  end

  def test_empty_iseq_lineno
    iseq = ISeq.compile(<<-EOS)
    # 1
    # 2
    def foo   # line 3 empty method
    end       # line 4
    1.time do # line 5 empty block
    end       # line 6
    class C   # line 7 empty class
    end
    EOS

    iseq.each_child{|ci|
      ary = ci.to_a
      type = ary[9]
      name = ary[5]
      line = ary[13].first
      case type
      when :method
        assert_equal "foo", name
        assert_equal 3, line
      when :class
        assert_equal '<class:C>', name
        assert_equal 7, line
      when :block
        assert_equal 'block in <compiled>', name
        assert_equal 5, line
      else
        raise "unknown ary: " + ary.inspect
      end
    }
  end

  def hexdump(bin)
    bin.unpack1("H*").gsub(/.{1,32}/) {|s|
      "#{'%04x:' % $~.begin(0)}#{s.gsub(/../, " \\&").tap{|_|_[24]&&="-"}}\n"
    }
  end

  def iseq_to_binary(iseq)
    iseq.to_binary
  rescue RuntimeError => e
    omit e.message if /compile with coverage/ =~ e.message
    raise
  end

  def assert_iseq_to_binary(code, mesg = nil)
    iseq = RubyVM::InstructionSequence.compile(code)
    bin = assert_nothing_raised(mesg) do
      iseq_to_binary(iseq)
    end
    10.times do
      bin2 = iseq_to_binary(iseq)
      assert_equal(bin, bin2, message(mesg) {diff hexdump(bin), hexdump(bin2)})
    end
    iseq2 = RubyVM::InstructionSequence.load_from_binary(bin)
    a1 = iseq.to_a
    a2 = iseq2.to_a
    assert_equal(a1, a2, message(mesg) {diff iseq.disassemble, iseq2.disassemble})
    if iseq2.script_lines
      assert_kind_of(Array, iseq2.script_lines)
    else
      assert_nil(iseq2.script_lines)
    end
    iseq2
  end

  def test_to_binary_source_hash
    code = "[1].each { |x| x }\nbegin; raise; rescue; defined?(Foo::Bar); end\nEND { }\n"
    hashes = ->(iseq) do
      list = [iseq.source_hash]
      iseq.each_child { |child| list.concat(hashes.(child)) }
      list
    end

    iseq = RubyVM::InstructionSequence.compile(code)
    expected = hashes.(iseq)
    assert_operator expected.size, :>=, 5
    assert_equal [iseq.source_hash], expected.uniq
    refute_nil iseq.source_hash

    assert_equal expected, hashes.(RubyVM::InstructionSequence.load_from_binary(iseq_to_binary(iseq)))
    assert_iseq_to_binary(code)
  end

  def test_to_binary_with_hidden_local_variables
    assert_iseq_to_binary("for _foo in bar; end")

    bin = iseq_to_binary(RubyVM::InstructionSequence.compile(<<-RUBY))
      Object.new.instance_eval do
        a = []
        def self.bar; [1] end
        for foo in bar
          a << (foo * 2)
        end
        a
      end
    RUBY
    v = RubyVM::InstructionSequence.load_from_binary(bin).eval
    assert_equal([2], v)
  end

  def test_to_binary_with_objects
    assert_iseq_to_binary("[]"+100.times.map{|i|"<</#{i}/"}.join)
    assert_iseq_to_binary("@x ||= (1..2)")
  end

  def test_load_from_binary_static_symbol_loaded_as_dynamic_symbol
    bin = iseq_to_binary(compile("def foo = :iseq_load_dsym_operand\n"))
    assert_separately(%w[-robjspace], <<~RUBY)
      dsym = ("iseq_load_dsym_" + "operand").to_sym
      RubyVM::InstructionSequence.load_from_binary(#{bin.dump}).eval
      assert_same(dsym, foo)
      wrapper = RubyVM::InstructionSequence.of(method(:foo))
      iseq = ObjectSpace.reachable_objects_from(wrapper).grep(ObjectSpace::InternalObjectWrapper).first
      assert_include(ObjectSpace.reachable_objects_from(iseq), dsym)
    RUBY
  end

  def test_load_from_binary_dynamic_symbol_loaded_as_static_symbol
    ("iseq_dump_dsym_" + "operand").to_sym
    dsym_bin = iseq_to_binary(compile("def dsym = :iseq_dump_dsym_operand\n"))
    ssym_bin = iseq_to_binary(compile("def ssym = :iseq_dump_ssym_operand\n"))
    assert_separately(%w[-robjspace], <<~RUBY)
      RubyVM::InstructionSequence.load_from_binary(#{dsym_bin.dump}).eval
      RubyVM::InstructionSequence.load_from_binary(#{ssym_bin.dump}).eval
      dsym_iseq = RubyVM::InstructionSequence.of(method(:dsym))
      ssym_iseq = RubyVM::InstructionSequence.of(method(:ssym))
      assert_equal(ObjectSpace.memsize_of(ssym_iseq), ObjectSpace.memsize_of(dsym_iseq))
      assert_equal(:iseq_dump_dsym_operand, dsym)
    RUBY
  end

  def test_to_binary_with_many_keywords
    # More keyword parameters than fit in the packed parameter word.
    req = Array.new(128) {|i| "r#{i}:" }.join(", ")
    opt = Array.new(128) {|i| "o#{i}: #{i}" }.join(", ")
    code = "Class.new { def m(#{req}, #{opt}, o128: [], **kw) [r127, o127, o128, kw] end }"
    iseq = assert_iseq_to_binary(code)
    kw = Array.new(128) {|i| [:"r#{i}", i] }.to_h

    assert_equal([127, 127, [], {}], iseq.eval.new.m(**kw))
    assert_equal([127, :a, :b, {x: 1}], iseq.eval.new.m(**kw, o127: :a, o128: :b, x: 1))
  end

  def test_to_binary_pattern_matching
    code = "case foo; in []; end"
    iseq = compile(code)
    assert_include(iseq.disasm, "TypeError")
    assert_include(iseq.disasm, "NoMatchingPatternError")
    EnvUtil.suppress_warning do
      assert_iseq_to_binary(code, "[Feature #14912]")
    end
  end

  def test_to_binary_dumps_nokey
    iseq = assert_iseq_to_binary(<<-RUBY)
      o = Object.new
      class << o
        def foo(**nil); end
      end
      o
    RUBY
    assert_equal([[:nokey]], iseq.eval.singleton_method(:foo).parameters)
  end

  def test_to_binary_dumps_noblock
    iseq = assert_iseq_to_binary(<<-RUBY)
      o = Object.new
      class << o
        def foo(&nil); end
      end
      o
    RUBY
    assert_equal([[:noblock]], iseq.eval.singleton_method(:foo).parameters)
  end

  def test_to_binary_line_info
    assert_iseq_to_binary("#{<<~"begin;"}\n#{<<~'end;'}", '[Bug #14660]').eval
    begin;
      class P
        def p; end
        def q; end
        E = ""
        N = "#{E}"
        attr_reader :i
      end
    end;

    # cleanup
    ::Object.class_eval do
      remove_const :P
    end
  end

  LAZY_LOAD_PRELUDE = <<~'RUBY'
    def lazy_load(src, file = "lazy.rb")
      bin = RubyVM::InstructionSequence.compile(src, file).to_binary
      RubyVM::InstructionSequence.load_from_binary(bin, lazy: true)
    end
  RUBY

  def test_load_from_binary_lazy
    assert_separately([], LAZY_LOAD_PRELUDE + <<~'RUBY')
      src = <<~'SRC'
        class LazyA
          def initialize = (@a = 1; @b = 2)
          def m1(a, b = 2, *r, k: 1, **kw, &blk) = [a, b, r, k, kw, blk&.call]
          def m2 = [1, 2].map { |x| [x].map { |y| y * 10 } }
          def m3
            yield 1
          rescue => e
            e.message
          end
          def m4(*a) = a
          ruby2_keywords :m4
          define_method(:m5) { |x| x * 3 }
          def self.sm = :sm
          P = ->(*a) { a }
          P.ruby2_keywords
        end
      SRC
      top = lazy_load(src)
      assert_equal(RubyVM::InstructionSequence.compile(src, "lazy.rb").to_a, top.to_a)
      bin = top.to_binary
      top.eval
      assert_equal(RubyVM::InstructionSequence.load_from_binary(bin).to_a, top.to_a)

      m1 = LazyA.instance_method(:m1)
      hash = m1.hash
      assert_equal([[:req, :a], [:opt, :b], [:rest, :r], [:key, :k], [:keyrest, :kw], [:block, :blk]], m1.parameters)
      assert_equal(-2, m1.arity)
      assert_equal(["lazy.rb", 3], m1.source_location)
      assert_equal(["block in m2"], [].tap { |a| RubyVM::InstructionSequence.of(LazyA.instance_method(:m2)).each_child { a << _1.label } })

      a = LazyA.new
      assert_equal([1, 2, [], 1, {}, :b], a.m1(1) { :b })
      assert_equal(hash, LazyA.instance_method(:m1).hash)
      assert_equal([[10], [20]], a.m2)
      assert_equal(1, a.m3 { _1 })
      assert_equal("x", a.m3 { raise "x" })
      assert_equal([{k: 1}], a.m4(k: 1))
      assert_equal(6, a.m5(2))
      assert_equal(:sm, LazyA.sm)
      assert_equal([{k: 1}], LazyA::P.(k: 1))

      bin = RubyVM::InstructionSequence.compile("class LazyB; def b = :b; end").to_binary
      src = bin.dup
      lazy = RubyVM::InstructionSequence.load_from_binary(src, lazy: true)
      src.replace("x" * src.bytesize)
      lazy.eval
      GC.start
      assert_equal(:b, LazyB.new.b)
    RUBY
  end

  def test_load_from_binary_lazy_with_path
    assert_separately([], <<~'RUBY')
      src = "class LazyPath; def m = __FILE__; def blk = [1].map { __FILE__ }; end"
      bin = RubyVM::InstructionSequence.compile(src, "/orig/a.rb", "/orig/a.rb").to_binary
      RubyVM::InstructionSequence.load_from_binary(bin, "/new/b.rb", "/real/b.rb", lazy: true).eval
      assert_equal("/new/b.rb", LazyPath.new.m)
      assert_equal(["/new/b.rb"], LazyPath.new.blk)
      assert_equal(["/new/b.rb", 1], LazyPath.instance_method(:m).source_location)
      assert_equal("/real/b.rb", RubyVM::InstructionSequence.of(LazyPath.instance_method(:m)).absolute_path)
    RUBY
  end

  def test_load_from_binary_lazy_method_body_on_first_call
    assert_separately(%w[-robjspace], LAZY_LOAD_PRELUDE + <<~'RUBY')
      def imemo_size = (GC.start; ObjectSpace.count_objects_size[:T_IMEMO])
      src = ->(name) { "class #{name}\n" + (1..200).map { "def m#{_1} = [#{_1}, :x#{_1}]" }.join("\n") + "\nend" }
      call_all = ->(klass) { (1..200).each { klass.new.public_send(:"m#{_1}") } }
      lazy_load(src["LazyG"]).eval
      before = imemo_size; call_all[LazyG]; lazy_delta = imemo_size - before
      RubyVM::InstructionSequence.load_from_binary(RubyVM::InstructionSequence.compile(src["EagerG"]).to_binary).eval
      before = imemo_size; call_all[EagerG]; eager_delta = imemo_size - before
      assert_operator(lazy_delta, :>, eager_delta + 200 * 100)
    RUBY
  end

  def test_load_from_binary_lazy_make_shareable
    assert_separately([], LAZY_LOAD_PRELUDE + <<~'RUBY')
      lazy_load(<<~'SRC').eval
        def lazy_shareable_read
          a = 1
          Ractor.make_shareable(nil.instance_exec { proc { [1].map { a } } })
        end
        def lazy_shareable_write
          a = 1
          Ractor.make_shareable(nil.instance_exec { proc { [1].each { a += 1 } } })
        end
      SRC
      assert_equal([1], lazy_shareable_read.call)
      assert_raise_with_message(Ractor::IsolationError, /outer variables \(a\)/) { lazy_shareable_write }
    RUBY
  end

  def test_load_from_binary_lazy_gc_compact
    omit "compaction is not supported on this platform" unless GC.respond_to?(:compact)
    assert_separately([], LAZY_LOAD_PRELUDE + <<~'RUBY')
      lazy_load("class LazyC; def deep = [1].map { [2].map { [3].map { |x| x } } }; def other = 7; end").eval
      GC.verify_compaction_references(expand_heap: true, toward: :empty)
      assert_equal([[[3]]], LazyC.new.deep)
      GC.verify_compaction_references(expand_heap: true, toward: :empty)
      assert_equal(7, LazyC.new.other)
    RUBY
  end

  def test_load_from_binary_lazy_tracepoint
    assert_separately([], LAZY_LOAD_PRELUDE + <<~'RUBY')
      src = "class LazyD\n def t\n  x = 1\n  [x].map { |y|\n    y + 1\n  }\n end\nend"
      lazy_load(src, "d.rb").eval
      lines = []
      TracePoint.new(:line) { |tp| lines << tp.lineno if tp.path == "d.rb" }.enable { LazyD.new.t }
      assert_equal([3, 4, 5], lines)

      lazy_load(src.sub("LazyD", "LazyE"), "e.rb").eval
      lines = []
      TracePoint.new(:line) { |tp| lines << tp.lineno }.enable(target: LazyE.instance_method(:t)) { LazyE.new.t }
      assert_equal([3, 4, 5], lines)
    RUBY
  end

  def test_load_from_binary_lazy_coverage
    assert_separately(%w[-rcoverage], LAZY_LOAD_PRELUDE + <<~'RUBY')
      iseq = lazy_load("class LazyF; def f = [1].map { _1 }; end")
      Coverage.start(lines: true)
      iseq.eval
      Coverage.result
      assert_equal([1], LazyF.new.f)
    RUBY
  end

  def test_load_from_binary_lazy_first_call_on_stack_overflow
    assert_separately([], LAZY_LOAD_PRELUDE + <<~'RUBY')
      lazy_load("class LazyS; def m = [1, 2].map { |x| x * 2 }; end").eval
      def r
        r
      rescue SystemStackError
        LazyS.new.m
      end
      assert_equal([2, 4], r)
      assert_equal([2, 4], LazyS.new.m)
    RUBY
  end

  def test_load_from_binary_lazy_ractor
    assert_ractor(LAZY_LOAD_PRELUDE + <<~'RUBY')
      lazy_load("class LazyR; " + (1..200).map { |i| "def self.r#{i} = [#{i}].map { |x| x }.first" }.join("; ") + "; end").eval
      rs = 4.times.map { Ractor.new { (1..200).sum { |i| LazyR.send(:"r#{i}") } } }
      assert_equal([20100] * 4, rs.map(&:value))
    RUBY
  end

  def collect_from_binary_tracepoint_lines(tracepoint_type, filename)
    iseq = RubyVM::InstructionSequence.compile(strip_lineno(<<-RUBY), filename)
      class A
        class B
          2.times {
            def self.foo
              _a = 'good day'
              raise
            rescue
              'dear reader'
            end
          }
        end
        B.foo
      end
    RUBY

    iseq_bin = iseq_to_binary(iseq)
    iseq = ISeq.load_from_binary(iseq_bin)
    lines = []
    TracePoint.new(tracepoint_type){|tp|
      next unless tp.path == filename
      lines << tp.lineno
    }.enable{
      EnvUtil.suppress_warning {iseq.eval}
    }

    lines
  ensure
    Object.send(:remove_const, :A) rescue nil
  end

  def test_to_binary_line_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:line, filename)

    assert_equal [1, 2, 3, 4, 4, 12, 5, 6, 8], lines, '[Bug #14702]'
  end

  def test_to_binary_class_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:class, filename)

    assert_equal [1, 2], lines, '[Bug #14702]'
  end

  def test_to_binary_end_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:end, filename)

    assert_equal [11, 13], lines, '[Bug #14702]'
  end

  def test_to_binary_return_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:return, filename)

    assert_equal [9], lines, '[Bug #14702]'
  end

  def assert_after_failed_binary_load(args, after)
    assert_separately(args, <<~'RUBY' + after)
      bin = RubyVM::InstructionSequence.compile("1 + 1").to_binary
      size = bin.unpack1("L", offset: 12)
      iseq_list_offset = bin.unpack1("L", offset: 28)
      # Point the top iseq at a truncated small value so its load raises before
      # allocating the body.
      bin << "\0"
      bin[12, 4] = [size + 1].pack("L")
      bin[iseq_list_offset, 4] = [size].pack("L")

      GC.disable
      assert_raise_with_message(RuntimeError, "invalid byte sequence") do
        RubyVM::InstructionSequence.load_from_binary(bin)
      end
    RUBY
  end

  def test_yjit_tracepoint_after_failed_binary_load
    omit "YJIT not built" unless defined?(RubyVM::YJIT)
    assert_after_failed_binary_load(["--yjit"], "TracePoint.new(:line) {}.enable {}\n")
  end

  def test_zjit_tracepoint_after_failed_binary_load
    omit "ZJIT not built" unless defined?(RubyVM::ZJIT)
    assert_after_failed_binary_load(["--zjit"], "TracePoint.new(:line) {}.enable {}\n")
  end

  def test_coverage_result_after_failed_binary_load
    assert_after_failed_binary_load(["-rcoverage"], "Coverage.start\nCoverage.result\n")
  end

  def test_to_binary_b_call_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:b_call, filename)

    assert_equal [3, 3], lines, '[Bug #14702]'
  end

  def test_to_binary_b_return_tracepoint
    filename = "#{File.basename(__FILE__)}_#{__LINE__}"
    lines = collect_from_binary_tracepoint_lines(:b_return, filename)

    assert_equal [10, 10], lines, '[Bug #14702]'
  end

  def test_iseq_of
    [
      proc{},
      method(:test_iseq_of),
      method(:test_iseq_of).to_proc,
      RubyVM::InstructionSequence.compile("p 1", __FILE__),
      begin; raise "error"; rescue => error; error.backtrace_locations[0]; end
    ].each{|src|
      iseq = RubyVM::InstructionSequence.of(src)
      assert_equal __FILE__, iseq.path
    }
  end

  def test_iseq_of_method_proc
    iseq = RubyVM::InstructionSequence.of(method(:test_iseq_of_method_proc).to_proc)
    assert_equal RubyVM::InstructionSequence.of(method(:test_iseq_of_method_proc)).disasm, iseq.disasm
    assert_equal "test_iseq_of_method_proc", iseq.label

    assert_nil RubyVM::InstructionSequence.of([].method(:<<).to_proc)
    assert_nil RubyVM::InstructionSequence.of(:to_s.to_proc)
  end

  def test_iseq_builtin_to_a
    invokebuiltin = eval(EnvUtil.invoke_ruby(['-e', <<~EOS], '', true).first)
      insns = RubyVM::InstructionSequence.of([].method(:pack)).to_a.last
      p insns.find { |insn| insn.is_a?(Array) && insn[0] == :opt_invokebuiltin_delegate_leave }
    EOS
    assert_not_nil(invokebuiltin)
    assert_equal([:func_ptr, :argc, :index, :name], invokebuiltin[1].keys)
  end

  def test_iseq_builtin_load
    Tempfile.create(["builtin", ".iseq"]) do |f|
      f.binmode
      f.write(iseq_to_binary(RubyVM::InstructionSequence.of(1.method(:abs))))
      f.close
      assert_separately(["-", f.path], "#{<<~"begin;"}\n#{<<~'end;'}")
      begin;
        bin = File.binread(ARGV[0])
        assert_raise(ArgumentError) do
          RubyVM::InstructionSequence.load_from_binary(bin)
        end
      end;
    end
  end

  def test_iseq_option_debug_level
    assert_raise(TypeError) {ISeq.compile("", debug_level: "")}
    assert_ruby_status([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      RubyVM::InstructionSequence.compile("", debug_level: 5)
    end;
  end

  def test_mandatory_only
    assert_separately [], <<~RUBY
      at0 = Time.at(0)
      assert_equal at0, Time.public_send(:at, 0, 0)
    RUBY
  end

  def test_mandatory_only_redef
    assert_separately ['-W0'], <<~RUBY
      port = Ractor::Port.new
      r = Ractor.new(port){|port|
        Float(10) # fill the mandatory only cache
        port << :filled
        Ractor.receive
        GC.start
        Float(30)
      }

      port.receive

      # Kernel is created by the main Ractor, so only the main Ractor can
      # redefine it. The redefinition should be visible from the other Ractor.
      module Kernel
        undef Float
        def Float(n)
          :new
        end
      end

      r << :redefined
      assert_equal :new, r.value
    RUBY
  end

  def test_ever_condition_loop
    assert_ruby_status([], "BEGIN {exit}; while true && true; end")
  end

  def test_short_circuited_loop_condition
    assert_ruby_status([], "while true || true; exit; end; abort")
    disasm = compile("while true || true; exit; end; abort").disasm
    assert_not_match(/^\d+ putnil\s*\n\d+ jump\s+\d+/m, disasm)
  end

  def test_nested_next_in_loop_condition
    assert_in_out_err([], <<~'RUBY', ["2"], [], "[Bug #22645]", success: true)
      iterations = 0
      until (iterations += 1) >= 2 || /#{next "#{next}"}/ =~ ""
        raise "unexpected loop body"
      end
      puts iterations
    RUBY
  end

  def test_break_in_loop_condition_in_when_clause
    # Keep case, when, and the loop on one line so a line event does not
    # prevent jump threading. [Bug #22658]
    each_compiler("->(match, cond) { case when match; while cond && (break :done); end; end }") do |iseq|
      run = iseq.eval
      assert_equal(:done, run.call(true, true))
      assert_nil(run.call(true, false))
      assert_nil(run.call(false, true))
    end

    each_compiler("->(match, cond) { [:before, (case when match; until cond && (break :done); break :body; end; end)] }") do |iseq|
      run = iseq.eval
      assert_equal([:before, :done], run.call(true, true))
      assert_equal([:before, :body], run.call(true, false))
      assert_equal([:before, nil], run.call(false, true))
    end
  end

  def test_loop_catch_entries_in_when_clause
    source = <<~'RUBY'
      matched = true
      checks = attempts = 0
      seen = []
      result = [:left, :right, (case when matched; while (checks += 1) <= 4
        begin
          attempts += 1
          raise
        rescue
          begin
            case attempts
            when 1 then retry
            when 2 then next :ignored
            when 3 then redo
            else break :done
            end
          ensure
            seen << attempts
          end
        end
      end; end), :after]
      [result, checks, seen]
    RUBY
    each_compiler(source) do |iseq|
      depths = iseq.to_a[12].to_h { |type, *, sp| [type, sp] }
      assert_equal({rescue: 2, retry: 2, break: 2, next: 2, redo: 2}, depths)
      assert_equal([[:left, :right, :done, :after], 2, [1, 2, 3, 4]], iseq.eval)
    end
  end

  def test_retry_in_singleton_class_receiver
    source = <<~'RUBY'
      n = 0
      begin
        n += 1
        raise if n == 1
      rescue
        class << (begin; retry; rescue; end); end
      end
      n
    RUBY
    each_compiler(source) do |iseq|
      assert_equal(2, iseq.eval)
    end
  end

  def test_ensure_lines_not_before_first_lineno
    source = <<~RUBY
      def m
        work
      ensure
        # comment

        cleanup
      end
    RUBY
    each_compiler(source) do |iseq|
      iseqs = [iseq]
      iseqs.each { |i| i.each_child { |child| iseqs << child } }
      ensure_iseq = iseqs.find { |i| i.label == "ensure in m" }
      assert_equal(6, ensure_iseq.first_lineno)
      assert_equal([6], ensure_iseq.to_a[13].grep(Integer).uniq)
    end
  end

  def test_rescue_modifier_lines_not_before_first_lineno
    assert_lines_not_before_first_lineno(<<~RUBY, "rescue in <compiled>" => 1)
      x = foo.
        bar rescue nil
    RUBY
  end

  def test_ensure_with_multiline_statement_lines_not_before_first_lineno
    assert_lines_not_before_first_lineno(<<~RUBY, "ensure in m" => 4)
      def m
        work
      ensure
        foo do
          bar
        end if c
      end
    RUBY
    assert_lines_not_before_first_lineno(<<~RUBY, "ensure in m" => 4)
      def m
        work
      ensure
        begin
          foo
        rescue
          bar
        end
        baz
      end
    RUBY
  end

  def test_lambda_parameters_lines_not_before_first_lineno
    assert_lines_not_before_first_lineno(<<~RUBY, "block in <compiled>" => 1)
      ->(a = 1,
         b: 2) {
      }
    RUBY
  end

  def assert_lines_not_before_first_lineno(source, expected_first_linenos)
    each_compiler(source) do |iseq|
      first_linenos = {}
      iseqs = [iseq]
      iseqs.each do |i|
        first_linenos[i.label] = i.first_lineno
        lines = i.to_a[13].grep(Integer)
        assert_operator(lines.min, :>=, i.first_lineno, i.label) unless lines.empty?
        i.each_child { |child| iseqs << child }
      end
      assert_equal(expected_first_linenos, first_linenos.slice(*expected_first_linenos.keys))
    end
  end

  def test_retry_at_threaded_rescue_entry
    source = <<~'RUBY'
      matched = true
      attempts = 0
      [:left, :right, (case when matched; begin; if true
        attempts += 1
        raise if attempts == 1
        :done
      end
      rescue
        retry
      end; end), attempts]
    RUBY
    each_compiler(source) do |iseq|
      # retry only restores the PC, so execution alone cannot detect a bad depth.
      retry_entry = iseq.to_a[12].find { |type, *| type == :retry }
      assert_equal(2, retry_entry.last)
      assert_equal([:left, :right, :done, 2], iseq.eval)
    end
  end

  def test_short_circuited_break_in_ensure
    assert_in_out_err(["--parser=parse.y"], <<~'RUBY', %w[OK], success: true)
      while false
        begin
          if false && (break if foo); end
        ensure
          puts 'BUG'
          exit!(false)
        end
      end
      raise 'OK' rescue puts $!
    RUBY
  end

  def test_short_circuited_return_in_ensure
    assert_in_out_err(["--parser=parse.y"], <<~'RUBY', ["ensure", "#<RuntimeError: boom>"], success: true)
      def m
        begin
          if false && (return if foo); end
          raise 'boom'
        ensure
          puts 'ensure'
        end
      end
      m rescue p $!
    RUBY
  end

  def test_return_value_preserves_stack_in_rescue
    ["return yield(:a, :b) rescue :fallback",
     "begin; return yield(:a, :b); rescue; :fallback; end"].each do |expression|
      source = <<~RUBY
        Class.new do
          def run(prefix)
            [prefix, (#{expression})]
          end
        end.new
      RUBY

      run = compile(source).eval.method(:run)
      # The array element must stay live while both arguments to yield are on the stack.
      assert_operator(ISeq.of(run).to_a[4][:stack_max], :>=, 3, expression)
      assert_equal([:a, :b], run.call(:prefix) { |a, b| [a, b] })
    end
  end

  def test_top_level_return_with_rescue_modifier
    assert_equal(12, compile('return Integer("12") rescue :fallback').eval)
    assert_equal(:fallback, compile('return Integer("x") rescue :fallback').eval)
  end

  def test_return_in_argument_with_rescue_and_ensure
    source = <<~RUBY
      runner = Class.new do
        def run(events)
          events.push(begin
            return :returned
          rescue StandardError
            events << :rescued
          ensure
            events << :ensured
          end)
          :unreachable
        end
      end.new

      events = []
      [runner.run(events), events]
    RUBY

    each_compiler(source) do |iseq|
      assert_equal([:returned, [:ensured]], iseq.eval)
    end
  end

  def test_short_circuited_return_in_ensure_does_not_cover_preceding_code
    assert_in_out_err(["--parser=parse.y"], <<~'RUBY', ["pre", "0"], success: true)
      $ensure_runs = 0
      def m
        raise 'pre'
        begin
          if false && (return if foo); end
        ensure
          $ensure_runs += 1
        end
      end
      begin
        m
      rescue => e
        puts e.message
      end
      puts $ensure_runs
    RUBY
  end

  def test_short_circuited_return_in_ensure_with_live_exit
    assert_in_out_err(["--parser=parse.y"], <<~'RUBY', [":ok", "1"], success: true)
      $ensure_runs = 0
      def m
        begin
          if false && (return if foo); end
          return :ok
        ensure
          $ensure_runs += 1
        end
      end
      p m
      p $ensure_runs
    RUBY
  end

  def test_break_in_ensure_overrides_return_in_loop
    source = <<~RUBY
      Array.[](:before, (while true
        begin
          return
        ensure
          break :after
        end
      end))
    RUBY

    each_compiler(source) do |iseq|
      assert_equal([:before, :after], iseq.eval)
    end
  end

  def test_unreachable_syntax_error
    mesg = /Invalid break/
    assert_syntax_error("false and break", mesg)
    assert_syntax_error("if false and break; end", mesg)
  end

  def test_unreachable_pattern_matching
    assert_in_out_err([], "true or 1 in 1")
    assert_in_out_err([], "true or (case 1; in 1; 1; in 2; 2; end)")
  end

  def test_unreachable_pattern_matching_in_if_condition
    assert_in_out_err([], "#{<<~"begin;"}\n#{<<~'end;'}", %w[1])
    begin;
      if true or {a: 0} in {a:}
        p 1
      else
        p a
      end
    end;
  end

  def test_unreachable_next_in_block
    bug20344 = '[ruby-core:117210] [Bug #20344]'
    assert_nothing_raised(SyntaxError, bug20344) do
      compile(<<~RUBY)
        proc do
          next

          case nil
          when "a"
            next
          when "b"
          when "c"
            proc {}
          end

          next
        end
      RUBY
    end
  end

  def test_unreachable_find_pattern_in_else_branch
    assert_in_out_err([], "if []; else; a => [*, 42, *]; end")
  end

  def test_unreachable_nested_find_pattern_keeps_its_input
    iseq = compile(<<~RUBY)
      emit(file, line, column, message, true || (rows in [*, [*, ^(needle), *], *]))
    RUBY

    # The optimizer may drop the entire match. If it keeps the inner loop,
    # it must also keep the call that supplies the outer loop's input.
    calls = iseq.to_a.last.grep(Array).filter_map { |_, operand| operand[:mid] if Hash === operand }
    assert_not_include(calls.take_while { |mid| mid != :rows }, :needle)
  end

  def test_serialize_outer_variable_access
    iseq = RubyVM::InstructionSequence.compile(<<~'RUBY')
      a = b = 1
      [-> { Ractor.shareable_proc { proc { a } } }, -> { Ractor.shareable_proc { proc { b = 2 } } }]
    RUBY
    reader, writer = RubyVM::InstructionSequence.load_from_binary(iseq_to_binary(iseq)).eval
    assert_predicate(reader.call, :frozen?)
    assert_raise_with_message(Ractor::IsolationError, /accesses outer variables \(b\)/) { writer.call }
  end

  def test_serialize_anonymous_outer_variables
    iseq = RubyVM::InstructionSequence.compile(<<~'RUBY')
      obj = Object.new
      def obj.test
        [1].each do
          raise "Oops"
        rescue
          return it
        end
      end
      obj
    RUBY

    binary = iseq_to_binary(iseq) # [Bug # 21370]
    roundtripped_iseq = RubyVM::InstructionSequence.load_from_binary(binary)
    object = roundtripped_iseq.eval
    assert_equal 1, object.test
  end

  def test_loading_kwargs_memory_leak
    assert_no_memory_leak([], "#{<<~"begin;"}", "#{<<~'end;'}", rss: true, samples: 5)
      a = RubyVM::InstructionSequence.compile("foo(bar: :baz)").to_binary
    begin;
      200_000.times do
        RubyVM::InstructionSequence.load_from_binary(a)
      end
    end;
  end

  def test_ibf_bignum
    iseq = RubyVM::InstructionSequence.compile("0x0"+"_0123_4567_89ab_cdef"*5)
    expected = iseq.eval
    result = RubyVM::InstructionSequence.load_from_binary(iseq_to_binary(iseq)).eval
    assert_equal expected, result, proc {sprintf("expected: %x, result: %x", expected, result)}
  end

  def test_compile_prism_with_file
    Tempfile.create(%w"test_iseq .rb") do |f|
      f.puts "_name = 'Prism'; puts 'hello'"
      f.flush
      f.rewind

      assert_nothing_raised(TypeError) do
        RubyVM::InstructionSequence.compile_prism(f)
      end
    end
  end

  def test_compile_prism_reads_from_supplied_file
    Dir.mktmpdir("test_iseq") do |directory|
      path = File.join(directory, "source.rb")
      File.write(path, "19")

      File.open(path, File::RDONLY | File::BINARY | File::SHARE_DELETE) do |file|
        File.rename(path, "#{path}.old")
        File.write(path, "42")

        assert_equal 19, RubyVM::InstructionSequence.compile_prism(file).eval
      end
    end
  end

  def test_prism_inputs_across_compile_warnings
    assert_separately(["--parser=prism"], <<~'RUBY')
      original = "{a: 0, a: 1, a: 'ok'}"
      expected_hash = EnvUtil.suppress_warning { RubyVM::InstructionSequence.compile(original).source_hash }
      source = original.dup
      file = +"test.rb"
      warnings = []
      Warning.define_singleton_method(:warn) do |message, **|
        warnings << message.split(':').first
        source.setbyte(original.index('ok'), 'x'.ord)
        file.setbyte(0, 'x'.ord)
      end

      iseq = RubyVM::InstructionSequence.compile(source, file)
      assert_equal({a: "ok"}, iseq.eval)
      assert_equal expected_hash, iseq.source_hash
      assert_equal %w[test.rb test.rb], warnings

      source = original + " " * 4096
      file = +"eval.rb"
      warnings.clear
      assert_equal({a: "ok"}, eval(source, nil, file))
      assert_equal %w[eval.rb eval.rb], warnings
    RUBY
  end

  def block_using_method
    yield
  end

  def block_unused_method
  end

  def test_unused_param
    a = RubyVM::InstructionSequence.of(method(:block_using_method)).to_a

    assert_equal true, a.dig(11, :use_block)

    b = RubyVM::InstructionSequence.of(method(:block_unused_method)).to_a
    assert_equal nil, b.dig(11, :use_block)
  end

  def test_compile_prism_with_invalid_object_type
    assert_raise(TypeError) do
      RubyVM::InstructionSequence.compile_prism(Object.new)
    end
  end

  def test_load_from_binary_only_accepts_string_param
    assert_raise(TypeError) do
      var_0 = 0
      RubyVM::InstructionSequence.load_from_binary(var_0)
    end
  end

  def test_load_from_binary_shorter_than_header
    binary = iseq_to_binary(compile('1 + 1'))
    [0, 4, 47].each do |len|
      assert_raise_with_message(RuntimeError, "broken binary format", "length #{len}") do
        RubyVM::InstructionSequence.load_from_binary(binary.byteslice(0, len))
      end
    end
  end

  def test_while_in_until_condition
    assert_in_out_err(["--dump=i", "-e", "until while 1; end; end"]) do |stdout, stderr, status|
      assert_include(stdout.shift, "== disasm:")
      assert_include(stdout.pop, "leave")
      assert_predicate(status, :success?)
    end
  end

  def test_compile_empty_under_gc_stress
    EnvUtil.under_gc_stress do
      RubyVM::InstructionSequence.compile_file(File::NULL)
    end
  end

  def test_compile_splat_keyword_hash
    assert_valid_syntax(source = "#{<<-"{#"}\n#{<<-'};'}", parser: :*)
    {#
      m c, *[s:], *[*y]
    };

    source = %[#{<<-"{#"}\n#{<<-"};"}]
    {#
      Class.new do
        def m(*args) = args
        def c = :c
        def s = :s
        def y = [:y]
        def run = #{source}
      end.new.run
    };

    each_compiler(source) do |iseq|
      assert_kind_of ISeq, iseq
      assert_equal [:c, {s: :s}, :y], iseq.eval
    end
  end

  def test_compile_invalid_yield_in_defined_until
    assert_syntax_error("#{<<-"{#"}\n#{<<-'};'}", /Invalid yield/)
    {#
      a
      return defined? -(1until yield)
    };
  end

  def test_compile_invalid_yield_in_ensure_head
    assert_syntax_error("#{<<-"{#"}\n#{<<-'};'}", /Invalid yield/)
    {#
      while true
        foo(begin
          1 until yield
        ensure
          nil
        end)
        break
      end
    };
  end

  def test_compile_splats_with_keyword_hash_in_middle
    each_compiler("#{<<-"{#"}\n#{<<-'};'}") do |iseq|
      {#
        Class.new do
          def foo(*args) = args
          def run
            foo(*[*[1]], *[j: 2], *[*[3]])
          end
        end.new.run
      };
      assert_equal [1, {j: 2}, 3], iseq.eval
    end
  end

  def each_compiler(src)
    COMPILE_METHODS.each do |compile|
      yield ISeq.__send__("compile_#{compile}", src)
    end
  end
end
