# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Section 3.5. Transitions to the states with annotations, and their redirects.
      class Transitions
        # @rbs!
        #   @lalr: LalrAutomaton
        #   @states: Array[State]
        #   @lookahead_set_filters: Array[Array[Bitmap::bitmap]?]
        #   @transition_symbols: Array[Array[Integer]?]
        #   @targets: Array[Array[Integer]?]
        #   @overridden: Array[Integer?]
        #   @closure_transition_symbols: Hash[State::SharedClosure, Array[Integer]]
        #   @closure_transition_targets: Hash[State::SharedClosure, Array[Integer]]
        #   @sources: Array[Integer]

        attr_reader :redirects #: Array[[Integer, Integer]]

        # @rbs (LalrAutomaton lalr, LookaheadSetFilters filters) -> void
        def initialize(lalr, filters)
          @lalr = lalr
          @states = lalr.states
          @lookahead_set_filters = filters.lookahead_set_filters
          @transition_symbols = []
          @targets = []
          @overridden = []
          @redirects = []
          @sources = annotated_state_predecessors(lalr)
        end

        # Definition 3.45. Visit the original predecessors and then every
        # isocore appended by copy during this traversal, in creation order.
        #
        # @rbs () { (Integer) -> void } -> void
        def each_source
          @sources.each { |source| yield source }
        end

        # Numbers of the symbols by which the state of LALR transits to states with
        # annotations, in ascending order. The IDs of the destinations are set to `@targets`.
        #
        # @rbs (Integer lalr_isocore) -> Array[Integer]
        def transition_symbols(lalr_isocore)
          @transition_symbols[lalr_isocore] ||= begin
            state = @states[lalr_isocore]
            sc = state.shared_closure
            shared = sc && @closure_transition_symbols[sc] || EMPTY
            targets = if sc && !shared.empty?
              @closure_transition_targets[sc] ||= shared.map { |sym| (sc.dests[sc.index[sym]] || raise).id }
            else
              EMPTY
            end
            if @lalr.own_syms(state).empty?
              @targets[lalr_isocore] = targets
              shared
            else
              merge_transition_symbols(state, shared, targets)
            end
          end
        end

        # @rbs (Integer state, Integer index) -> Integer
        def destination(state, index)
          (@targets[state] || raise)[index]
        end

        # Definition 3.47, lines 13-19. A copy inherits the redirects made so far.
        # Unmodified rows stay shared until the first redirect.
        #
        # @rbs (Integer original, Integer id) -> void
        def copy(original, id)
          @sources << id
          transition_symbols(original)
          targets = @targets[original] || raise
          @overridden[id] = @overridden[original]
          @targets[id] = @overridden[id] ? targets.dup : targets
        end

        # Definition 3.47 (compute_state), lines 20 and 25
        #
        # @rbs (Integer state, Integer index, Integer dest) -> void
        def redirect(state, index, dest)
          targets = @targets[state] || raise
          targets = @targets[state] = targets.dup unless @overridden[state]
          targets[index] = dest
          @redirects << [state, dest]
          @overridden[state] = (@overridden[state] || 0) | 1 << index
        end

        # @rbs () { (Integer, Array[Integer]) -> void } -> void
        def each_annotated_state_predecessor
          @sources.each { |source| yield source, @targets[source] || raise }
        end

        # @rbs (Array[Integer] lalr_isocores) -> void
        def apply(lalr_isocores)
          @overridden.each_with_index do |overridden, id|
            next unless overridden

            syms = transition_symbols(lalr_isocores[id])
            apply_redirects(@states[id], syms, @targets[id] || raise, overridden)
          end
        end

        private

        # IDs of the states which transit to a state with annotations, in ascending
        # order, and the symbols of such transitions shared in closures.
        #
        # @rbs (LalrAutomaton lalr) -> Array[Integer]
        def annotated_state_predecessors(lalr)
          marks = [] #: Array[bool]
          closure_transition_symbols = {} #: Hash[State::SharedClosure, Array[Integer]]
          closure_transition_symbols.compare_by_identity
          @lookahead_set_filters.each_with_index do |filter, id|
            next unless filter

            if (preds = lalr.kernel_preds[id])
              preds.each { |pred| marks[pred.id] = true }
            end
            list = lalr.closure_preds[id]
            next unless list

            i = 0
            size = list.size
            while i < size
              sc = list[i] #: State::SharedClosure
              symbols = closure_transition_symbols[sc]
              unless symbols
                symbols = closure_transition_symbols[sc] = []
                sc.states.each { |pred| marks[pred.id] = true }
              end
              symbols << sc.syms[list[i + 1]]
              i += 2
            end
          end
          closure_transition_symbols.each_value(&:sort!)
          @closure_transition_symbols = closure_transition_symbols
          closure_transition_targets = {} #: Hash[State::SharedClosure, Array[Integer]]
          @closure_transition_targets = closure_transition_targets.compare_by_identity

          sources = [] #: Array[Integer]
          marks.each_with_index { |mark, id| sources << id if mark }
          sources
        end

        # A kernel transition overrides the shared destination for the same symbol,
        # even when the new destination has no lookahead filter.
        #
        # @rbs (State state, Array[Integer] shared, Array[Integer] targets) -> Array[Integer]
        def merge_transition_symbols(state, shared, targets)
          own_syms = @lalr.own_syms(state)
          own_dests = @lalr.own_dests(state)
          syms = [] #: Array[Integer]
          dests = [] #: Array[Integer]
          i = 0
          j = 0
          while i < shared.size || j < own_syms.size
            if j == own_syms.size || (i < shared.size && shared[i] < own_syms[j])
              syms << shared[i]
              dests << targets[i]
              i += 1
            else
              sym = own_syms[j]
              i += 1 if shared[i] == sym
              dest = own_dests[j].id
              if @lookahead_set_filters[dest]
                syms << sym
                dests << dest
              end
              j += 1
            end
          end
          @targets[state.id] = dests
          syms
        end

        # @rbs (State state, Array[Integer] syms, Array[Integer] dests, Integer overridden) -> void
        def apply_redirects(state, syms, dests, overridden)
          own_syms = state.own_syms.dup
          own_to_items = state.own_to_items.dup
          own_dests = state.own_dests.dup
          sc = state.shared_closure
          # Both lists are sorted, so the insertion point only moves forward.
          j = 0
          Bitmap.each(overridden) do |i|
            sym = syms[i]
            dest = @states[dests[i]]
            j += 1 while j < own_syms.size && own_syms[j] < sym
            if own_syms[j] == sym
              own_dests[j] = dest
            else
              sc || raise
              own_syms.insert(j, sym)
              own_to_items.insert(j, sc.to_items[sc.index[sym]])
              own_dests.insert(j, dest)
            end
            j += 1
          end
          state.replace_core_transitions(own_syms, own_to_items, own_dests)
        end
      end
    end
  end
end
