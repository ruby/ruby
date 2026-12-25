# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module RandomSentence
    # Parses generated sentences with the parser tables and counts the ones that
    # conflict resolution removed from the language.
    class Validator
      attr_reader :rejections #: Hash[[Integer, Grammar::Symbol?], Integer]

      # @rbs (Interpreter::Machine machine) -> void
      def initialize(machine)
        @machine = machine
        @rejections = Hash.new(0)
      end

      # @rbs (Array[Grammar::Symbol] symbols) -> bool
      def accept?(symbols)
        eof = symbols.index(&:eof_symbol?)
        raise ArgumentError, "tokens after YYEOF" if eof && eof + 1 < symbols.length

        result = @machine.run(symbols.map(&:number))
        return true if result.outcome == :accept

        @rejections[[result.stack.fetch(-1), result.lookahead]] += 1
        false
      end
    end
  end
end
