# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Index the original compact states before Phase 3 redirects any transitions.
      class LalrAutomaton
        # @rbs!
        #   @kernel_preds: Array[Array[State]?]
        #   @closure_preds: Array[Array[untyped]?]
        #   @rule_classes: Hash[Integer, Integer]?
        #   @kernel_indexes: Array[Hash[Integer, Integer]?]
        #   @followers: Hash[State::SharedClosure, Hash[Integer, GotoFollows]]
        #   @own_syms: Array[Array[Integer]]
        #   @own_dests: Array[Array[State]]
        #   @term_count: Integer

        attr_reader :states #: Array[State]
        attr_reader :lookaheads #: Lookaheads
        attr_reader :grammar #: Grammar
        attr_reader :creators #: Array[Integer]
        attr_reader :closure_bits #: Array[Bitmap::bitmap]

        # @rbs (Array[State] states, Lookaheads lookaheads, Grammar grammar, Array[Integer] creators, Array[Bitmap::bitmap] closure_bits) -> void
        def initialize(states, lookaheads, grammar, creators, closure_bits)
          @states = states
          @lookaheads = lookaheads
          @closure_bits = closure_bits
          @grammar = grammar
          @creators = creators
          @own_syms = states.map(&:own_syms)
          @own_dests = states.map(&:own_dests)
          @term_count = grammar.terms.size
          @kernel_indexes = []
          @kernel_preds = EMPTY
          @closure_preds = EMPTY
          @followers = {}
          @followers.compare_by_identity
        end

        # @rbs (State state) -> Array[Integer]
        def own_syms(state)
          @own_syms[state.id]
        end

        # @rbs (State state) -> Array[State]
        def own_dests(state)
          @own_dests[state.id]
        end

        # @rbs (State::SharedClosure sc, Integer nterm) -> GotoFollows
        def goto_follows(sc, nterm)
          (@followers[sc] ||= {})[nterm] ||= GotoFollows.new(sc, @lookaheads.closure_reads(sc, nterm), closure_dependencies(sc, nterm))
        end

        # @rbs (State::SharedClosure sc, Integer nterm) -> GotoFollows?
        def cached_goto_follows(sc, nterm)
          @followers.dig(sc, nterm)
        end

        # Definitions 3.20 (always_follows) and 3.16 (follow_kernel_items)
        #
        # @rbs (State state, Integer nterm) -> [Bitmap::bitmap, Integer]
        def goto_dependencies(state, nterm)
          sc = state.shared_closure
          sc ? goto_follows(sc, nterm).for_state(state.id) : [0, 0]
        end

        # Definition 3.15 (Predecessors)
        #
        # Predecessors of states which transit by kernel items.
        #
        # @rbs () -> Array[Array[State]?]
        def kernel_preds
          return @kernel_preds unless @kernel_preds.equal?(EMPTY)

          kernel_preds = [] #: Array[Array[State]?]
          @own_dests.each_with_index do |dests, id|
            state = @states[id]
            dests.each do |dest|
              (kernel_preds[dest.id] ||= []) << state
            end
          end
          @kernel_preds = kernel_preds
        end

        # Definition 3.15 (Predecessors)
        #
        # Predecessors of states which transit only by closure items, as pairs of
        # a closure and the index of the symbol.
        #
        # @rbs () -> Array[Array[untyped]?]
        def closure_preds
          return @closure_preds unless @closure_preds.equal?(EMPTY)

          closure_preds = [] #: Array[Array[untyped]?]
          @lookaheads.closures.each do |sc|
            dests = sc.dests
            i = 0
            size = dests.size
            while i < size
              dest = dests[i]
              (closure_preds[dest.id] ||= []) << sc << i if dest
              i += 1
            end
          end
          @closure_preds = closure_preds
        end

        # Index of the kernel item of the state before the dot of the kernel item moved.
        #
        # @rbs (State pred, State::Item kernel) -> Integer?
        def previous_item_index(pred, kernel)
          indexes = (@kernel_indexes[pred.id] ||= begin
            table = {} #: Hash[Integer, Integer]
            pred.kernels.each_with_index { |item, i| table[item.uid || raise] = i }
            table
          end)
          indexes[(kernel.uid || raise) - 1]
        end

        # Index of the kernel item of the predecessor which State::Item#predecessor_item_of?
        # finds for the kernel item.
        #
        # @rbs (State pred, State::Item kernel) -> Integer
        def predecessor_item_index(pred, kernel)
          classes = (@rule_classes ||= rule_classes)
          if classes.empty?
            previous_item_index(pred, kernel) || raise
          else
            position = kernel.position - 1
            id = kernel.rule_id
            rule_class = classes.fetch(id, id)
            pred.kernels.index do |item|
              item.position == position && classes.fetch(id = item.rule_id, id) == rule_class
            end || raise
          end
        end

        private

        # States of the closure in which more than closure_reads follows the
        # transition by the nonterminal: lookahead sets of kernel items, or read sets
        # of the transitions which kernel items take part in. Maps the IDs of the
        # states to the two values of goto_dependencies.
        #
        # @rbs (State::SharedClosure sc, Integer nterm) -> Hash[Integer, [Bitmap::bitmap, Integer]]
        def closure_dependencies(sc, nterm)
          result = {} #: Hash[Integer, [Bitmap::bitmap, Integer]]
          reach_and_reads = @lookaheads.reach_and_reads(sc, nterm)
          return result unless reach_and_reads

          reach, common = reach_and_reads
          lookaheads = @lookaheads
          term_count = @term_count
          sc.states.each do |state|
            value = common
            syms = @own_syms[state.id]
            dests = @own_dests[state.id]
            i = syms.size - 1
            while i >= 0 && (n = syms[i]) >= term_count
              value |= lookaheads.read_set(dests[i]) if reach[n] == 1
              i -= 1
            end
            kernel_bits = 0
            bit = 1
            state.kernels.each do |item|
              next_num = item.next_num
              kernel_bits |= bit if next_num >= term_count && reach[next_num] == 1 && item.rest_nullable?
              bit <<= 1
            end
            result[state.id] = [value, kernel_bits] if kernel_bits != 0 || value != common
          end
          result
        end

        # Mapping from the ID of a rule to the smallest ID of the rules which are equal
        # to it, for the rules which are equal to another rule.
        #
        # @rbs () -> Hash[Integer, Integer]
        def rule_classes
          classes = {} #: Hash[Integer, Integer]
          firsts = {} #: Hash[Array[Integer], Grammar::Rule]
          groups = {} #: Hash[Array[Integer], Array[Grammar::Rule]]
          @grammar.rules.each do |rule|
            key = [rule.lineno || 0, rule.lhs.number, *rule.rhs.map(&:number)]
            if (first = firsts[key])
              (groups[key] ||= [first]) << rule
            else
              firsts[key] = rule
            end
          end
          return classes if groups.empty?

          groups.each_value do |rules|
            rules.each_with_index do |rule, i|
              next if classes.key?(rule.id)
              j = i + 1
              while j < rules.size
                other = rules[j]
                if !classes.key?(other.id) && rule == other
                  classes[rule.id] = rule.id
                  classes[other.id] = rule.id
                end
                j += 1
              end
            end
          end
          classes
        end
      end
    end
  end
end
