# rbs_inline: enabled
# frozen_string_literal: true

require_relative "event"
require_relative "machine/result"
require_relative "machine/table_error"

module Lrama
  class Interpreter
    class Machine
      attr_reader :final #: Integer

      # @rbs (Context context, Grammar grammar) -> void
      def initialize(context, grammar)
        @context = context
        @pact = context.yypact
        @pgoto = context.yypgoto
        @term_count = context.yyntokens
        @final = context.yyfinal
        @terms = grammar.terms.map { |term| [term.number, term] }.to_h
        @rules = grammar.rules.map { |rule| [rule.id + 1, rule] }.to_h
        @eof_token = grammar.eof_symbol.number
        @error_token = grammar.error_symbol.number
        @state_count = context.yynstates
      end

      # @rbs (Array[Integer] tokens, ?eof: bool) ?{ (Event::t) -> void } -> Result
      def run(tokens, eof: true, &emit)
        return parse(tokens, &emit) if eof || tokens.last == @eof_token

        prefix = parse(tokens, end_token: nil, &emit)
        return prefix unless prefix.outcome == :incomplete

        probe_eof(tokens, prefix, &emit)
      end

      # @rbs (Integer state) -> Array[Grammar::Symbol]
      def expected_tokens(state)
        return [] unless reads_lookahead?(state)

        base = @pact.fetch(state)
        (0...@term_count).each_with_object([]) do |token, expected|
          next if token == @error_token
          entry = table_entry(base + token, token)
          expected << @terms.fetch(token) if entry && entry != @context.yytable_ninf
        end
      end

      # @rbs (Integer number) -> Grammar::Rule
      def rule(number)
        @rules.fetch(number)
      end

      # @rbs (Integer state) -> bool
      def reads_lookahead?(state)
        @pact.fetch(state) != @context.yypact_ninf
      end

      # Read the raw LR table, including error productions. Only the input loop rejects YYerror.
      # @rbs (Integer state, Integer? token) -> Integer
      def action(state, token)
        if token && reads_lookahead?(state)
          entry = table_entry(@pact.fetch(state) + token, token)
          return entry == @context.yytable_ninf ? 0 : entry if entry
        end
        -@context.yydefact.fetch(state)
      end

      # @rbs (Integer state, Integer lhs) -> Integer
      def goto(state, lhs)
        nonterminal = lhs - @term_count
        table_entry(@pgoto.fetch(nonterminal) + state, state) || @context.yydefgoto.fetch(nonterminal)
      end

      private

      # Commit the EOF probe's stack and trace only if the prefix is a complete sentence.
      # @rbs (Array[Integer] tokens, Result prefix) ?{ (Event::t) -> void } -> Result
      def probe_eof(tokens, prefix, &emit)
        events = [] #: Array[Event::t]
        record = ->(event) { events << event } if emit
        probe = parse(tokens, stack: prefix.stack.dup, position: tokens.size + 1, &record)
        return prefix unless probe.outcome == :accept

        events.each(&emit) if emit
        probe
      end

      # @rbs (Array[Integer] tokens, ?end_token: Integer?, ?stack: Array[Integer], ?position: Integer) ?{ (Event::t) -> void } -> Result
      def parse(tokens, end_token: @eof_token, stack: [0], position: 1, &emit)
        lookahead = nil #: Integer?
        visits = [] #: Array[Integer]

        while (state = stack.fetch(-1)) != @final
          if !lookahead && reads_lookahead?(state)
            lookahead = tokens.fetch(position - 1, end_token)
            return Result.new(:incomplete, nil, nil, stack, []) unless lookahead
            return reject(stack, position, lookahead, &emit) if lookahead == @error_token
          end

          transition = action(state, lookahead)
          return reject(stack, position, lookahead, &emit) if transition.zero?

          check_progress!(visits, position)
          if transition.negative?
            reduce(stack, visits, rule(-transition), &emit)
            next
          end

          shift(stack, transition, position, lookahead, &emit)
          if position <= tokens.size
            position += 1
            visits.clear
          else
            visits << 0
          end
          lookahead = nil
        end

        emit&.call(Event::Accept.new)
        Result.new(:accept, nil, nil, stack, [])
      end

      # @rbs (Array[Integer] stack, Integer position, Integer? lookahead) ?{ (Event::t) -> void } -> Result
      def reject(stack, position, lookahead, &emit)
        token = lookahead && @terms.fetch(lookahead)
        emit&.call(Event::Reject.new(position, token, stack.dup))
        Result.new(:reject, position, token, stack, expected_tokens(stack.fetch(-1)))
      end

      # @rbs (Array[Integer] stack, Integer transition, Integer position, Integer? lookahead) ?{ (Event::t) -> void } -> void
      def shift(stack, transition, position, lookahead, &emit)
        token = @terms.fetch(lookahead || raise("shift without lookahead"))
        emit&.call(Event::Shift.new(stack.fetch(-1), transition, token, position))
        stack << transition
      end

      # @rbs (Array[Integer] stack, Array[Integer] visits, Grammar::Rule rule) ?{ (Event::t) -> void } -> void
      def reduce(stack, visits, rule, &emit)
        state = stack.fetch(-1)
        popped = stack.pop(rule.rhs.size)
        next_state = goto(stack.fetch(-1), rule.lhs.number)
        stack << next_state
        # A reduction replaces the popped states with one goto state.
        visits << 0 if popped.empty?
        visits.pop(popped.size - 1) if popped.size > 1
        emit&.call(Event::Reduce.new(rule, popped, next_state, state))
      end

      # @rbs (Array[Integer] visits, Integer position) -> void
      def check_progress!(visits, position)
        # With fixed input, revisiting a state above the same stack prefix repeats the computation.
        visits << 0 if visits.empty?
        visits[-1] = visits.fetch(-1) + 1
        if visits.fetch(-1) > @state_count || visits.size > @state_count
          raise TableError, "LR table made no progress at token #{position}"
        end
      end

      # @rbs (Integer index, Integer key) -> Integer?
      def table_entry(index, key)
        @context.yytable.fetch(index) if index.between?(0, @context.yylast) && @context.yycheck[index] == key
      end
    end
  end
end
