# rbs_inline: enabled
# frozen_string_literal: true

require_relative "generator/derivation"

module Lrama
  module RandomSentence
    class Generator
      # @rbs (Grammar grammar, ?random: Random) -> void
      def initialize(grammar, random: Random.new)
        @random = random
        @min_len = {} #: Hash[Integer, Integer]
        @min_height = {} #: Hash[Integer, Integer]
        rules = usable_rules(grammar)
        @rules = rules.group_by { |rule| rule.lhs.number }
        @rule_len = rules.map { |rule| [rule.id, rule_len(rule) || raise] }.to_h
        @shortest = @rules.transform_values { |candidates| shortest_rule(candidates) }
      end

      # The number of tokens in the shortest sentence derived from the symbol.
      # @rbs (Grammar::Symbol symbol) -> Integer?
      def min_len(symbol)
        symbol.term? ? 1 : @min_len[symbol.number]
      end

      # The height of the derivation tree of the shortest sentence. Each rule on
      # the shortest path has children of smaller height, so it always terminates.
      # @rbs (Grammar::Symbol symbol) -> Integer?
      def min_height(symbol)
        symbol.term? ? 0 : @min_height[symbol.number]
      end

      # @rbs (Grammar::Symbol symbol) -> bool
      def generatable?(symbol)
        !min_len(symbol).nil?
      end

      # @rbs (Grammar::Symbol symbol) -> Array[Grammar::Symbol]
      def terminals(symbol)
        seen = { symbol.number => symbol }
        queue = [symbol]
        queue.each do |nterm|
          @rules.fetch(nterm.number).flat_map(&:rhs).each do |sym|
            next if seen.key?(sym.number)
            seen[sym.number] = sym
            queue << sym if sym.nterm?
          end
        end
        seen.values.select(&:term?)
      end

      # @rbs (Grammar::Symbol symbol, length: Integer) ?{ (Grammar::Rule) -> void } -> Array[Grammar::Symbol]
      def generate(symbol, length:)
        raise ArgumentError, "#{symbol.name} derives no sentence" unless generatable?(symbol)

        tokens = [] #: Array[Grammar::Symbol]
        stack = [[symbol, length, 0]] #: Array[[Grammar::Symbol, Integer, Integer]]
        until stack.empty?
          sym, budget, same_budget_depth = stack.pop || raise
          if sym.term?
            tokens << sym
            next
          end
          # After this many steps at the same budget, a nonterminal has repeated.
          budget = 0 if same_budget_depth >= @rules.size
          rule = choose_rule(sym, budget)
          yield rule if block_given?
          stack.concat(allocate(rule, budget, same_budget_depth).reverse)
        end
        tokens
      end

      # Returns the tokens and the rules applied in leftmost derivation order.
      # @rbs (Grammar::Symbol symbol, length: Integer) -> Derivation
      def derive(symbol, length:)
        rules = [] #: Array[Grammar::Rule]
        tokens = generate(symbol, length: length) { |rule| rules << rule }
        Derivation.new(tokens, rules)
      end

      private

      # @rbs (Grammar grammar) -> Array[Grammar::Rule]
      def usable_rules(grammar)
        rules = grammar.nterms.reject(&:accept_symbol?).flat_map do |nterm|
          grammar.find_productive_rules_by_symbol(nterm).reject { |rule| rule.rhs.any?(&:error_symbol?) }
        end
        # Removing error productions can leave other nonterminals unproductive.
        compute_shortest_derivations(rules)
        rules.select { |rule| rule.rhs.all? { |sym| generatable?(sym) } }
      end

      # @rbs (Array[Grammar::Rule] candidates) -> Grammar::Rule
      def shortest_rule(candidates)
        candidates.min_by { |rule| [@rule_len.fetch(rule.id), rule_height(rule), rule.id] } || raise
      end

      # @rbs (Array[Grammar::Rule] rules) -> void
      def compute_shortest_derivations(rules)
        loop do
          changed = false
          rules.each do |rule|
            len = rule_len(rule)
            next unless len
            height = rule_height(rule)
            lhs = rule.lhs.number
            next unless shorter?(lhs, len, height)
            @min_len[lhs] = len
            @min_height[lhs] = height
            changed = true
          end
          break unless changed
        end
      end

      # @rbs (Integer lhs, Integer len, Integer height) -> bool
      def shorter?(lhs, len, height)
        current = @min_len[lhs]
        return true unless current
        return len < current if len != current

        height < @min_height.fetch(lhs)
      end

      # @rbs (Grammar::Rule rule) -> Integer?
      def rule_len(rule)
        rule.rhs.sum { |sym| min_len(sym) || (return nil) }
      end

      # @rbs (Grammar::Rule rule) -> Integer
      def rule_height(rule)
        heights = rule.rhs.map { |sym| min_height(sym) || raise }
        (heights.max || 0) + 1
      end

      # @rbs (Grammar::Symbol symbol, Integer budget) -> Grammar::Rule
      def choose_rule(symbol, budget)
        return @shortest.fetch(symbol.number) if budget <= (min_len(symbol) || 0)

        candidates = @rules.fetch(symbol.number).select { |rule| @rule_len.fetch(rule.id) <= budget }
        candidates.sample(random: @random) || raise
      end

      # @rbs (Grammar::Rule rule, Integer budget, Integer same_budget_depth) -> Array[[Grammar::Symbol, Integer, Integer]]
      def allocate(rule, budget, same_budget_depth)
        spare = [budget - @rule_len.fetch(rule.id), 0].max
        rule.rhs.map.with_index(1) do |sym, index|
          extra = index == rule.rhs.size ? spare : @random.rand(0..spare)
          spare -= extra
          child_budget = (min_len(sym) || 0) + extra
          [sym, child_budget, child_budget == budget ? same_budget_depth + 1 : 0]
        end
      end
    end
  end
end
