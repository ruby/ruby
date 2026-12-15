# frozen_string_literal: true

return if RUBY_ENGINE == "ruby" && RUBY_VERSION < "3.4"

require_relative "../test_helper"
require_relative "find_fixtures"

module Ruby::Prism
  class FindTest < TestCase
    Fixtures = FindFixtures
    FIXTURES_PATH = File.expand_path("find_fixtures.rb", __dir__)
    MATCHING_AST = defined?(::Ruby::Prism::AST_VERSION) && ::Ruby::Prism::AST_VERSION == Ruby::Prism::AST_VERSION
    compiling_prism = !defined?(RubyVM::InstructionSequence) || RubyVM::InstructionSequence.compile("").to_a[4][:parser] == :prism

    # === Method / UnboundMethod tests ===

    if compiling_prism
      def test_simple_method
        assert_def_node Ruby::Prism.find(Fixtures::Methods.instance_method(:simple_method)), :simple_method
      end

      def test_method_with_params
        node = Ruby::Prism.find(Fixtures::Methods.instance_method(:method_with_params))
        assert_def_node node, :method_with_params
        assert_equal 3, node.parameters.requireds.length
      end

      def test_method_with_block_param
        assert_def_node Ruby::Prism.find(Fixtures::Methods.instance_method(:method_with_block)), :method_with_block
      end

      def test_singleton_method
        assert_def_node Ruby::Prism.find(Fixtures::Methods.method(:singleton_method_fixture)), :singleton_method_fixture
      end

      def test_utf8_method_name
        assert_def_node Ruby::Prism.find(Fixtures::Methods.instance_method(:été)), :été
      end

      def test_inline_method
        assert_def_node Ruby::Prism.find(Fixtures::Methods.instance_method(:inline_method)), :inline_method
      end

      def test_bound_method
        obj = Object.new
        obj.extend(Fixtures::Methods)
        assert_def_node Ruby::Prism.find(obj.method(:simple_method)), :simple_method
      end
    end

    # === Proc / Lambda tests ===

    if compiling_prism
      def test_simple_proc
        assert_not_nil Ruby::Prism.find(Fixtures::Procs::SIMPLE_PROC)
      end

      def test_simple_lambda
        assert_not_nil Ruby::Prism.find(Fixtures::Procs::SIMPLE_LAMBDA)
      end

      def test_multi_line_lambda
        assert_not_nil Ruby::Prism.find(Fixtures::Procs::MULTI_LINE_LAMBDA)
      end

      def test_do_block_proc
        assert_not_nil Ruby::Prism.find(Fixtures::Procs::DO_BLOCK_PROC)
      end
    end

    # === define_method tests ===

    if compiling_prism
      def test_define_method
        assert_not_nil Ruby::Prism.find(Fixtures::DefineMethod.instance_method(:dynamic))
      end

      def test_define_method_bound
        obj = Object.new
        obj.extend(Fixtures::DefineMethod)
        assert_not_nil Ruby::Prism.find(obj.method(:dynamic))
      end
    end

    # === for loop test ===

    if compiling_prism
      def test_for_loop_proc
        node = Ruby::Prism.find(Fixtures::ForLoop::FOR_PROC)
        assert_instance_of ForNode, node
      end
    end

    # === Thread::Backtrace::Location tests ===

    def test_backtrace_location_zero_division
      location = zero_division_location
      assert_not_nil location, "could not find backtrace location in fixtures file"
      assert_backtrace_node(location, "a / b")
    end

    def test_backtrace_location_name_error
      location = begin
        Fixtures::Errors.call_undefined
      rescue NameError => e
        fixture_backtrace_location(e)
      end

      assert_not_nil location, "could not find backtrace location in fixtures file"
      assert_backtrace_node(location, "undefined_method_call")
    end

    def test_backtrace_location_from_caller
      # caller_locations returns locations for the current call stack
      location = caller_locations(0, 1).first
      assert_backtrace_node(location)
    end

    def test_backtrace_location_eval_returns_nil
      location = begin
        eval("raise 'eval error'")
      rescue RuntimeError => e
        e.backtrace_locations.find { |loc| loc.path == "(eval)" || loc.label&.include?("eval") }
      end

      # eval locations have no file on disk
      assert_nil Ruby::Prism.find(location) if location
    end

    # === Edge cases ===

    def test_nil_source_location
      # Built-in methods have nil source_location
      assert_nil Ruby::Prism.find(method(:puts))
    end

    def test_argument_error_on_wrong_type
      assert_raise(ArgumentError) { Ruby::Prism.find("not a callable") }
      assert_raise(ArgumentError) { Ruby::Prism.find(42) }
      assert_raise(ArgumentError) { Ruby::Prism.find(nil) }
    end

    def test_eval_returns_nil
      # eval'd code has no file on disk
      m = eval("proc { 1 }")
      assert_nil Ruby::Prism.find(m)
    end

    if compiling_prism
      def test_multiple_methods_on_same_line
        assert_def_node Ruby::Prism.find(Fixtures::MultipleOnLine.method(:first)), :first
        assert_def_node Ruby::Prism.find(Fixtures::MultipleOnLine.method(:second)), :second
      end
    end

    # == Source range

    if compiling_prism && (defined?(::RubyVM) || -> {}.respond_to?(:source_range))
      def test_multiple_lambdas_on_same_line
        assert_equal "-> { 1 }", Ruby::Prism.find(Fixtures::MultipleOnLine::A)&.slice
        assert_equal "-> { 2 }", Ruby::Prism.find(Fixtures::MultipleOnLine::B)&.slice
      end
    end

    # === Node identity with node_id (CRuby only) ===

    if compiling_prism && defined?(RubyVM::InstructionSequence) && MATCHING_AST
      def test_node_id_matches_iseq
        m = Fixtures::Methods.instance_method(:simple_method)
        node = Ruby::Prism.find(m)
        assert_equal node_id_of(m), node.node_id
      end

      def test_node_id_for_lambda
        node = Ruby::Prism.find(Fixtures::Procs::SIMPLE_LAMBDA)
        assert_equal node_id_of(Fixtures::Procs::SIMPLE_LAMBDA), node.node_id
      end

      def test_node_id_for_proc
        node = Ruby::Prism.find(Fixtures::Procs::SIMPLE_PROC)
        assert_equal node_id_of(Fixtures::Procs::SIMPLE_PROC), node.node_id
      end

      def test_node_id_for_define_method
        m = Fixtures::DefineMethod.instance_method(:dynamic)
        node = Ruby::Prism.find(m)
        assert_equal node_id_of(m), node.node_id
      end

      def test_node_id_for_backtrace_location
        location = zero_division_location
        assert_not_nil location
        expected_node_id = RubyVM::AbstractSyntaxTree.node_id_for_backtrace_location(location)

        node = Ruby::Prism.find(location)
        assert_equal expected_node_id, node.node_id
      end
    end

    private

    def assert_backtrace_node(location, slice = nil)
      node = Ruby::Prism.find(location)

      if defined?(RubyVM::InstructionSequence) && !MATCHING_AST && !location.respond_to?(:source_range)
        assert_nil node
      else
        assert_not_nil node
        assert_equal slice, node.slice if slice
      end
    end

    def assert_def_node(node, expected_name)
      assert_instance_of DefNode, node
      assert_equal expected_name, node.name
    end

    def fixture_backtrace_location(exception)
      exception.backtrace_locations.find { |loc| loc.path == FIXTURES_PATH }
    end

    def zero_division_location
      Fixtures::Errors.divide(1, 0)
    rescue ZeroDivisionError => e
      fixture_backtrace_location(e)
    end

    def node_id_of(callable)
      RubyVM::InstructionSequence.of(callable).to_a[4][:node_id]
    end
  end
end
