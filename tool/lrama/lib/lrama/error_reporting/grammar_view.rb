# rbs_inline: enabled
# frozen_string_literal: true

require "did_you_mean"

require_relative "simulator"
require_relative "redgraph"

module Lrama
  module ErrorReporting
    # Numbers in the matcher are the symbol and state indices of this parser.
    class GrammarView
      attr_reader :simulator #: Simulator
      attr_reader :start_name #: String
      attr_reader :state_count, :term_count #: Integer
      attr_reader :symbol_numbers #: Array[Integer]
      attr_reader :gotos #: Array[Hash[Integer, Integer]]

      # @rbs (Grammar grammar, States states, Context context) -> void
      def initialize(grammar, states, context)
        @states = states.states
        @state_count = @states.size
        @term_count = context.yyntokens
        @symbols = grammar.symbols.sort_by(&:number)
        @symbol_numbers = @symbols.reject(&:accept_symbol?).map(&:number)
        @start_name = grammar.rules.first.rhs.first.name
        @inline = grammar.parameterized_rules.select(&:inline?).map(&:name)
        @names = {} #: Hash[String, Integer]
        @symbols.reject(&:midrule?).each do |symbol|
          @names[symbol.name] = symbol.number
          @names[symbol.alias_name] = symbol.number if symbol.alias_name
        end
        @by_symbol = @states.drop(1).group_by { |state| state.accessing_symbol.number }
        @filters = {} #: Hash[[String?, Array[String]], Array[Integer]]
        @gotos = @states.map do |state|
          state.nterm_transitions.map { |tr| [tr.next_sym.number, tr.to_state.id] }.to_h
        end
        @reductions = nil
        @simulator = Simulator.new(context, grammar)
      end

      # @rbs (String name) -> Integer
      def symbol_number(name)
        # Parameterized rules are expanded to identifiers in the generated grammar.
        key = name
        if name.include?("(") && !name.start_with?("'", '"')
          key = name.scan(/'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|[^\s(),]+/).join("_")
        end
        @names.fetch(key) do
          raise Error, "inlined rule #{name} has no stack frame" if @inline.include?(name.split("(").first)
          candidate = DidYouMean::SpellChecker.new(dictionary: @names.keys).correct(key).first
          hint = candidate ? "; did you mean #{candidate}?" : ""
          raise Error, "unknown grammar symbol #{name}#{hint}"
        end
      end

      # @rbs (String name) -> Integer
      def terminal_number(name)
        number = symbol_number(name)
        raise Error, "expected a terminal, got #{name}" if number >= term_count
        number
      end

      # @rbs (String name) -> Array[Integer]
      def first(name)
        number = symbol_number(name)
        raise Error, "first(#{name}) requires a nonterminal" if number < term_count
        @symbols.fetch(number).first_set.map(&:number)
      end

      # @rbs (Integer number) -> String
      def symbol_name(number)
        return "YYEMPTY" if number == -2
        @symbols.fetch(number).name
      end

      # @rbs (Integer state) -> String
      def stack_symbol(state)
        symbol = @states.fetch(state).accessing_symbol
        return "_" if symbol.midrule?
        name = symbol.name
        return symbol.alias_name || "_" if name == "." || name == "_"
        # Expanded parameterized names can contain quoted arguments inside an identifier.
        return name if /\A#{Lrama::Lexer::IDENTIFIER_PATTERN}\z/.match?(name) || name.start_with?("'", '"')
        "_"
      end

      # The journal starts at state zero and is reset by every shift.
      # @rbs () -> Integer
      def stack_tops
        @stack_tops ||= Bitmap.from_array([0] + @states.select { |state| state.accessing_symbol.term? }.map(&:id))
      end

      # @rbs () -> Array[Integer]
      def stack_predecessors
        @stack_predecessors ||= begin
          masks = Array.new(state_count, 0)
          @states.each do |state|
            state.selected_transitions.each { |tr| masks[tr.to_state.id] |= 1 << state.id }
          end
          masks
        end
      end

      # @rbs (Integer number) -> String?
      def symbol_tag(number)
        tag = @symbols.fetch(number).tag
        tag && tag.s_value[1...-1]
      end

      # @rbs (Integer number) -> Array[Integer]
      def symbol_states(number)
        (@by_symbol[number] || []).map(&:id)
      end

      # @rbs (Array[Integer]? states, Integer number) -> Array[Integer]
      def follow_symbol(states, number)
        return symbol_states(number) unless states
        from = Bitmap.from_array(states)
        symbol_states(number).select { |id| (stack_predecessors.fetch(id) & from) != 0 }
      end

      # @rbs (String? lhs, Array[String] parts) -> Array[Integer]
      def filter(lhs, parts)
        raise Error, "item filter requires a dot (.)" unless parts.include?(".")

        @filters[[lhs, parts]] ||= begin
          lhs_id = symbol_number(lhs) if lhs
          raise Error, "expected nonterminal on left of filter: #{lhs}" if lhs_id && lhs_id < term_count
          glob = parts.map { |x| %w[. _ _*].include?(x) ? x : symbol_number(x) }
          dots = {} #: Hash[Integer, Array[Integer]]
          @states.select do |state|
            state.items.any? do |item|
              next false if lhs_id && item.lhs.number != lhs_id
              (dots[item.rule_id] ||= matching_dots(glob, item.rhs.map(&:number))).include?(item.position)
            end
          end.map(&:id)
        end
      end

      # @rbs () -> bool
      def error_without_lookahead?
        parser = @simulator.parser
        @states.any? do |state|
          state.id != parser.final && !parser.reads_lookahead?(state.id) && parser.action(state.id, nil).zero?
        end
      end

      # @rbs () -> Redgraph
      def redgraph
        @redgraph ||= Redgraph.new(self)
      end

      # @rbs () -> Array[Array[[Integer, Integer, Integer]]]
      def reductions
        @reductions ||= begin
          parser = @simulator.parser
          @states.map do |state|
            actions = Hash.new(0)
            term_count.times do |t|
              action = parser.action(state.id, t)
              # Rule 1 is the augmented start production.
              actions[-action] |= 1 << t if action < -1
            end
            actions.map do |number, mask|
              rule = parser.rule(number)
              [rule.lhs.number, rule.rhs.size, mask]
            end
          end
        end
      end

      private

      # @rbs (Array[Integer | String] glob, Array[Integer] rhs) -> Array[Integer]
      def matching_dots(glob, rhs)
        positions = [] #: Array[Integer]
        glob.each_index do |dot|
          next unless glob[dot] == "."
          before = prefix_lengths(glob.first(dot), rhs)
          after = prefix_lengths(glob.drop(dot + 1).reverse, rhs.reverse)
          positions.concat(before & after.map { |n| rhs.size - n })
        end
        positions
      end

      # @rbs (Array[Integer | String] glob, Array[Integer] rhs) -> Array[Integer]
      def prefix_lengths(glob, rhs)
        positions = [0]
        glob.each do |part|
          break if positions.empty?
          case part
          when "." then next
          when "_*" then positions = (positions.min..rhs.size).to_a
          else
            positions = positions.select { |i| i < rhs.size && (part == "_" || rhs[i] == part) }.map { |i| i + 1 }
          end
        end
        positions
      end
    end
  end
end
