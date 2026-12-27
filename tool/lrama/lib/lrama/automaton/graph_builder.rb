# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    class GraphBuilder
      # @rbs (States states, Grammar grammar, lr_type: Symbol, grammar_file: String, defines: Hash[String, String?]) -> Graph
      def self.build(states, grammar, lr_type:, grammar_file:, defines:)
        if [Encoding::BINARY, Encoding::US_ASCII].include?(grammar_file.encoding)
          grammar_file = grammar_file.dup.force_encoding(Encoding::UTF_8)
        else
          grammar_file = grammar_file.encode(Encoding::UTF_8)
        end
        raise ArgumentError, "grammar filename is not valid UTF-8" unless grammar_file.valid_encoding?

        meta = Meta.new(lrama_version: VERSION, lr_type: lr_type, grammar_file: grammar_file, defines: defines.sort.to_h)
        new(grammar).build(states, meta)
      end

      # @rbs (Grammar grammar) -> void
      def initialize(grammar)
        @grammar = grammar
        @keys = Normalizer.new(grammar)
      end

      # @rbs (States states, Meta meta) -> Graph
      def build(states, meta)
        symbols = @grammar.symbols.map do |sym|
          SymbolInfo.new(name: @keys.symbol_key(sym), kind: sym.term? ? :term : :nterm, display_name: sym.display_name)
        end
        original = states.states_in_creation_order
        @state_ids = original.each_with_index.to_h
        Graph.new(meta: meta, symbols: symbols, rules: @grammar.rules.map { |r| @keys.rule_key(r) },
                  states: original.map { |state| node(state) }).sort!
      end

      private

      # @rbs (State state) -> Node
      def node(state)
        unconditional = state.reduces.size == 1 && state.term_transitions.empty?
        default = state.default_reduction_rule
        resolutions = state.resolved_conflicts.map do |resolved|
          Resolution.new(symbol: @keys.symbol_key(resolved.symbol), rule: @keys.rule_key(resolved.reduce.rule),
                         which: resolved.which, by_precedence: resolved.resolved_by_precedence)
        end
        Node.new(
          id: @state_ids.fetch(state),
          accessing_symbol: @keys.symbol_key(state.accessing_symbol),
          kernel: state.kernels.map { |item| @keys.item_key(item) },
          transitions: state.transitions.map { |action| transition(action) },
          reductions: state.reduces.map { |action| reduction(action, unconditional) },
          default_reduction: default && @keys.rule_key(default),
          conflicts: state.conflicts.map { |c| conflict(c) },
          resolutions: resolutions,
          split_from: state.split_state? ? @state_ids.fetch(state.lalr_isocore) : nil
        )
      end

      # @rbs (State::transition action) -> Transition
      def transition(action)
        shift = action.is_a?(State::Action::Shift)
        Transition.new(symbol: @keys.symbol_key(action.next_sym), kind: shift ? :shift : :goto,
                       to: @state_ids.fetch(action.to_state), selected: !(action.is_a?(State::Action::Shift) && action.not_selected))
      end

      # @rbs (State::Action::Reduce action, bool unconditional) -> Reduction
      def reduction(action, unconditional)
        unless unconditional || action.rule.initial_rule?
          tokens = action.look_ahead || raise("Missing lookahead for rule #{action.rule.id}")
          lookahead = tokens.map { |sym| @keys.symbol_key(sym) }
          selected = action.selected_look_ahead.compact.map { |sym| @keys.symbol_key(sym) }
        end
        Reduction.new(rule: @keys.rule_key(action.rule), lookahead: lookahead, selected: selected)
      end

      # @rbs (State::conflict conflict) -> Conflict
      def conflict(conflict)
        rules = if conflict.is_a?(State::ShiftReduceConflict)
          [@keys.rule_key(conflict.reduce.rule)]
        else
          [conflict.reduce1.rule, conflict.reduce2.rule].sort_by(&:id).map { |rule| @keys.rule_key(rule) }
        end
        Conflict.new(type: conflict.type, symbols: conflict.symbols.map { |sym| @keys.symbol_key(sym) }, rules: rules)
      end
    end
  end
end
