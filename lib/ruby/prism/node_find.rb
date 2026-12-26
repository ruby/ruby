# frozen_string_literal: true
# :markup: markdown
#--
# rbs_inline: enabled

module Ruby::Prism
  # Finds the Ruby::Prism AST node corresponding to a given Method, UnboundMethod,
  # Proc, or Thread::Backtrace::Location.
  #
  # This module is autoloaded so that programs that don't use Ruby::Prism.find don't
  # pay for its definition.
  module NodeFind # :nodoc:
    # Whether or not it is safe to rely on the AST structure if we reparse.
    AST_VERSION_MATCH = defined?(::Ruby::Prism::AST_VERSION) ? (::Ruby::Prism::AST_VERSION == AST_VERSION) : false #: bool
    private_constant :AST_VERSION_MATCH

    # A wrapper around RubyVM::InstructionSequence that exposes the metadata.
    class ISeq # :nodoc:
      attr_reader :parser #: Symbol?
      attr_reader :source_hash #: Integer?
      attr_reader :node_id #: Integer?
      attr_reader :code_location #: [Integer, Integer, Integer, Integer]?
      attr_reader :script_lines #: Array[String]?

      #: (Method | UnboundMethod | Proc | Thread::Backtrace::Location callable) -> ISeq?
      def self.of(callable)
        (iseq = ::RubyVM::InstructionSequence.of(callable)) ? new(iseq) : nil
      end

      #: (RubyVM::InstructionSequence iseq) -> void
      def initialize(iseq)
        @parser, @source_hash, @node_id, @code_location = iseq.to_a[4].values_at(:parser, :source_hash, :node_id, :code_location)
        @script_lines = iseq.script_lines if iseq.respond_to?(:script_lines)
      end
    end
    private_constant :ISeq

    class << self
      # Find the node for the given callable or backtrace location.
      #
      #: (Method | UnboundMethod | Proc | Thread::Backtrace::Location callable) -> Node?
      def find(callable)
        filepath =
          case callable
          when Method, UnboundMethod, Proc
            (source_location = callable.source_location) && source_location[0]
          when Thread::Backtrace::Location
            callable.absolute_path || callable.path
          else
            raise ArgumentError, "Expected a Method, UnboundMethod, Proc, or Thread::Backtrace::Location, got #{callable.class}"
          end

        parse_result = nil
        if filepath && File.readable?(filepath)
          result = Ruby::Prism.parse_file(filepath)
          parse_result = result if result.success?
        end

        if defined?(::RubyVM)
          return unless parse_result

          # Get the instruction sequence of the callable. If we have it, we can
          # do smarter source location resolution. Otherwise we have to fall
          # back to checking the #source_range method.
          return source_range_find(callable, parse_result) if !(iseq = ISeq.of(callable))

          if iseq.parser != :prism
            if callable.respond_to?(:syntax_tree) && (node = callable.syntax_tree).is_a?(RubyVM::AbstractSyntaxTree::Node)
              return rubyvm_ast_find(node, parse_result)
            elsif iseq.script_lines && (node = RubyVM::AbstractSyntaxTree.of(callable, keep_script_lines: true))
              return rubyvm_ast_find(node, parse_result)
            else
              return
            end
          end

          # If we get this far, then we are going to re-parse the source to find
          # the node corresponding to the node id in the iseq. In order to trust
          # that, we need to verify that the source hash hasn't changed. If we
          # are on a Ruby that doesn't report the source hash, then we are going
          # to hope.
          if (source_hash = iseq.source_hash)
            return if source_hash != parse_result.source.checksum
          end

          case callable
          when Method, UnboundMethod, Proc
            rubyvm_iseq_of_find(parse_result, iseq) ||
              rubyvm_code_location_find(parse_result, iseq) ||
              source_range_find(callable, parse_result)
          when Thread::Backtrace::Location
            rubyvm_backtrace_location_find(callable, parse_result) ||
              source_range_find(callable, parse_result)
          end
        else
          case callable
          when Method, UnboundMethod
            source_range_find(callable, parse_result) ||
              line_method_find(callable, parse_result)
          when Proc
            source_range_find(callable, parse_result) ||
              line_lambda_find(callable, parse_result) ||
              line_proc_find(callable, parse_result)
          when Thread::Backtrace::Location
            source_range_find(callable, parse_result) ||
              line_backtrace_location_find(callable, parse_result)
          end
        end
      end

      private

      # Find the node at the given location in the parse result.
      #
      #: (ParseResult parse_result, Integer start_line, Integer start_column, Integer end_line, Integer end_column) -> Node?
      def location_find(parse_result, start_line, start_column, end_line, end_column)
        start_offset = parse_result.source.byte_offset(start_line, start_column)
        end_offset = parse_result.source.byte_offset(end_line, end_column)

        parse_result.value.tunnel(start_line, start_column).reverse_each do |node|
          if node.start_offset == start_offset && node.end_offset == end_offset
            return node
          end
        end

        nil
      end

      # Find the node for the given callable using the #source_range.
      #
      #: (Method | UnboundMethod | Proc | Thread::Backtrace::Location callable, ParseResult? parse_result) -> Node?
      def source_range_find(callable, parse_result)
        return unless parse_result && callable.respond_to?(:source_range)

        begin
          source_range = callable.source_range
        rescue ArgumentError, RuntimeError, SystemCallError
          return
        end

        location_find(parse_result, source_range.start_line, source_range.start_column, source_range.end_line, source_range.end_column) if source_range
      end

      # Find the node for the given callable using its RubyVM syntax tree.
      #
      #: (RubyVM::AbstractSyntaxTree::Node node, ParseResult parse_result) -> Node?
      def rubyvm_ast_find(node, parse_result)
        script_lines = parse_result.source.source.lines("\n")
        if (data_loc = parse_result.data_loc)
          script_lines = script_lines.take(data_loc.start_line)
        end

        location_find(parse_result, node.first_lineno, node.first_column, node.last_lineno, node.last_column) if node.script_lines == script_lines
      end

      # Parse the callable's source and locate its node using the ISeq header.
      #
      #: (ParseResult parse_result, ISeq iseq) -> Node?
      def rubyvm_iseq_of_find(parse_result, iseq)
        return if !AST_VERSION_MATCH

        parse_result.value.find { |node| node.node_id == iseq.node_id }
      end

      # Finds a callable by the source range recorded in its instruction sequence.
      #
      #: (ParseResult parse_result, ISeq iseq) -> Node?
      def rubyvm_code_location_find(parse_result, iseq)
        return if !(code_location = iseq.code_location)

        parse_result.value.find do |node|
          case node.type
          when :def_node, :block_node, :for_node
            code_location == [node.start_line, node.start_column, node.end_line, node.end_column]
          when :lambda_node
            lambda_node = node #: Ruby::Prism::LambdaNode
            code_location == [node.start_line, node.start_column, node.end_line, node.end_column] ||
              code_location == [node.start_line, lambda_node.operator_loc.end_column, node.end_line, node.end_column]
          else
            false
          end
        end
      end

      # Find the node for the given backtrace location using node_id.
      #
      #: (Thread::Backtrace::Location location, ParseResult parse_result) -> Node?
      def rubyvm_backtrace_location_find(location, parse_result)
        return if !AST_VERSION_MATCH || !RubyVM::AbstractSyntaxTree.respond_to?(:node_id_for_backtrace_location)

        node_id = RubyVM::AbstractSyntaxTree.node_id_for_backtrace_location(location)
        parse_result.value.find { |node| node.node_id == node_id }
      end

      # Find the node for the given method by matching on name and line.
      #
      #: (Method | UnboundMethod callable, ParseResult? parse_result) -> Node?
      def line_method_find(callable, parse_result)
        return if !(source_location = callable.source_location) || !parse_result

        name = callable.name
        start_line = source_location[1]

        parse_result.value.find do |node|
          case node
          when DefNode
            node.name == name && node.location.start_line == start_line
          when CallNode
            node.block.is_a?(BlockNode) && node.location.start_line == start_line
          else
            false
          end
        end
      end

      # Find the node for the given lambda by matching on line.
      #
      #: (Proc callable, ParseResult? parse_result) -> Node?
      def line_lambda_find(callable, parse_result)
        return if !callable.lambda?
        return if !(source_location = callable.source_location) || !parse_result

        start_line = source_location[1]

        parse_result.value.find do |node|
          case node
          when LambdaNode
            node.location.start_line == start_line
          when CallNode
            node.block.is_a?(BlockNode) && node.location.start_line == start_line
          else
            false
          end
        end
      end

      # Find the node for the given proc by matching on line.
      #
      #: (Proc callable, ParseResult? parse_result) -> Node?
      def line_proc_find(callable, parse_result)
        return if !(source_location = callable.source_location) || !parse_result

        start_line = source_location[1]

        parse_result.value.find do |node|
          case node
          when ForNode
            node.location.start_line == start_line
          when CallNode
            node.block.is_a?(BlockNode) && node.location.start_line == start_line
          else
            false
          end
        end
      end

      # Find the node for the given backtrace location by matching on line.
      #
      #: (Thread::Backtrace::Location location, ParseResult? parse_result) -> Node?
      def line_backtrace_location_find(location, parse_result)
        return if !parse_result

        start_line = location.lineno

        parse_result.value.find { |node| node.location.start_line == start_line }
      end
    end
  end
end
