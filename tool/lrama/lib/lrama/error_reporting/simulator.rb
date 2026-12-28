# rbs_inline: enabled
# frozen_string_literal: true

require_relative "simulator/result"

module Lrama
  module ErrorReporting
    class Simulator
      EMPTY = -2

      attr_reader :parser #: Interpreter::Machine

      # @rbs (Context context, Grammar grammar) -> void
      def initialize(context, grammar)
        @parser = Interpreter::Machine.new(context, grammar)
      end

      # @rbs (Array[Integer] tokens) ?{ () -> void } -> Result
      def parse(tokens)
        reductions = [] #: Array[Array[Integer]]
        last_shift = 0
        result = @parser.run(tokens) do |event|
          yield if block_given?
          case event
          when Interpreter::Event::Shift
            last_shift = event.position - 1
            reductions.clear
          when Interpreter::Event::Reduce
            reductions << event.popped_states
          end
        end
        position = result.position
        return Result.new(true, result.stack, 0, last_shift) unless position

        if result.lookahead&.error_symbol?
          raise ArgumentError, "token #{position}: YYerror signals a scanner error; interpret does not simulate error recovery"
        end

        # Undo just the reductions since the last shift. Each replaced its RHS with one goto.
        stack = result.stack
        reductions.reverse_each do |popped|
          stack.pop
          stack.concat(popped)
        end
        Result.new(false, stack, result.lookahead&.number || EMPTY, position - 1)
      rescue Interpreter::Machine::TableError => e
        raise ArgumentError, e.message
      end
    end
  end
end
