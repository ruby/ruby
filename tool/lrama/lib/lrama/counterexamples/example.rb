# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Counterexamples
    class Example
      # TODO: rbs-inline 0.11.0 doesn't support instance variables.
      #       Move these type declarations above instance variable definitions, once it's supported.
      #       see: https://github.com/soutaro/rbs-inline/pull/149
      #
      # @rbs!
      #   @path1: ::Array[StateItem]
      #   @path2: ::Array[StateItem]
      #   @conflict: State::conflict
      #   @conflict_symbols: ::Array[Grammar::Symbol]
      #   @conflict_symbol: Grammar::Symbol
      #   @counterexamples: Counterexamples
      #   @derivations1: Derivation
      #   @derivations2: Derivation

      attr_reader :path1 #: ::Array[StateItem]
      attr_reader :path2 #: ::Array[StateItem]
      attr_reader :conflict #: State::conflict
      attr_reader :conflict_symbols #: ::Array[Grammar::Symbol]
      attr_reader :conflict_symbol #: Grammar::Symbol

      # path1 is shift conflict when S/R conflict
      # path2 is always reduce conflict
      #
      # @rbs (Array[StateItem] path1, Array[StateItem] path2, State::conflict conflict, Grammar::Symbol conflict_symbol, Counterexamples counterexamples) -> void
      def initialize(path1, path2, conflict, conflict_symbol, counterexamples)
        @path1 = path1
        @path2 = path2
        @conflict = conflict
        @conflict_symbols = [conflict_symbol]
        @conflict_symbol = conflict_symbol
        @counterexamples = counterexamples
      end

      # @rbs () -> (:shift_reduce | :reduce_reduce)
      def type
        @conflict.type
      end

      # @rbs () -> State::Item
      def path1_item
        @path1.last.item
      end

      # @rbs () -> State::Item
      def path2_item
        @path2.last.item
      end

      # @rbs () -> Derivation
      def derivations1
        @derivations1 ||= _derivations(path1)
      end

      # @rbs () -> Derivation
      def derivations2
        @derivations2 ||= _derivations(path2)
      end

      # @rbs () -> String
      def example1
        example_strings[0]
      end

      # @rbs () -> String
      def example2
        example_strings[1]
      end

      # @rbs () -> bool
      def same_example?
        example1 == example2
      end

      # @rbs () -> String
      def conflict_label
        labels = conflict_symbols.map { |symbol| Counterexamples.symbol_name(symbol) }
        "#{labels.one? ? 'token' : 'tokens'} #{labels.join(", ")}"
      end

      # @rbs () -> String
      def conflict_description
        "#{type.to_s.tr('_', '/')} conflict on #{conflict_label}"
      end

      # @rbs () { (String) -> void } -> void
      def each_line
        shared = same_example?
        shift = type == :shift_reduce
        yield "#{shared ? 'Example' : 'First example'}: #{example1}"
        yield shift ? "Shift derivation" : "First Reduce derivation"
        derivations1.render_strings_for_report.each { |line| yield "  #{line}" }
        yield "Second example: #{example2}" unless shared
        yield shift ? "Reduce derivation" : "Second Reduce derivation"
        derivations2.render_strings_for_report.each { |line| yield "  #{line}" }
      end

      # @rbs () -> [Array[StateItem], Array[StateItem], Grammar::Symbol?]
      def merge_key
        # The paths determine both derivations unless a right branch expands the lookahead.
        token = conflict_symbol if derivations1.expands_lookahead? || derivations2.expands_lookahead?
        [path1, path2, token]
      end

      private

      # @rbs (Array[StateItem] state_items) -> Derivation
      def _derivations(state_items)
        derivation = nil #: Derivation
        current = :production
        last_state_item = state_items.last #: StateItem
        lookahead_sym = last_state_item.item.end_of_rule? ? @conflict_symbol : nil

        state_items.reverse_each do |si|
          item = si.item

          case current
          when :production
            derivation = Derivation.new(item, derivation)
            current = si.type

            if lookahead_sym && item.next_next_sym && item.next_next_sym.first_set.include?(lookahead_sym)
              si2 = @counterexamples.transitions[[si, item.next_sym]]
              derivation.right = find_derivation_for_symbol(si2, lookahead_sym)
              lookahead_sym = nil
            end

          when :transition
            current = si.type
            derivation = Derivation.new(item, derivation) if current == :start
          else
            raise "BUG: Unknown #{current}"
          end

          break if current == :start
        end

        derivation
      end

      # @rbs (StateItem state_item, Grammar::Symbol sym) -> Derivation?
      def find_derivation_for_symbol(state_item, sym)
        if state_item.item.next_sym.nterm? && (direct = @counterexamples.terminal_production(state_item, sym))
          return Derivation.new(state_item.item, Derivation.new(direct.item, nil))
        end

        queue = [[state_item]]
        visited = Set.new #: Set[StateItem]

        while (sis = queue.shift)
          si = sis.last
          next if si.item.end_of_rule?

          next unless visited.add?(si)
          next_sym = si.item.next_sym

          if next_sym == sym
            derivation = nil

            sis.reverse_each do |si|
              derivation = Derivation.new(si.item, derivation)
            end

            return derivation
          end

          if next_sym.nterm? && next_sym.first_set.include?(sym)
            @counterexamples.productions[si].each do |next_si|
              next if next_si.item.empty_rule?
              first = next_si.item.next_sym
              next if first.term? && first != sym
              queue << (sis + [next_si])
            end
          end

          # Skipping a nullable prefix advances the same production, without adding a child.
          if sis.size > 1 && next_sym.nullable && si.item.next_next_sym
            next_si = @counterexamples.transitions[[si, next_sym]]
            queue << (sis.take(sis.size - 1) + [next_si])
          end
        end
      end

      # @rbs () -> [String, String]
      def example_strings
        @example_strings ||= build_example_strings
      end

      # @rbs () -> [String, String]
      def build_example_strings
        candidates = {} #: Hash[[Grammar::Symbol, Array[String]], bool]
        first = derivations1.render_symbols_for_example do |lhs, symbols|
          candidates[[lhs, symbols]] = true
        end

        # The last match in a bottom-up traversal is the outermost shared example.
        shared = nil #: Array[String]?
        second = derivations2.render_symbols_for_example do |lhs, symbols|
          shared = symbols if candidates[[lhs, symbols]]
        end

        if shared
          text = shared.join(" ")
          [text, text]
        else
          [first.join(" "), second.join(" ")]
        end
      end
    end
  end
end
