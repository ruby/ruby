# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Section 3.5 (Phase 3). Split states in creation order and record redirects.
      class Isocores
        # @rbs!
        #   @lalr: LalrAutomaton
        #   @filters: LookaheadSetFilters
        #   @lalr_count: Integer
        #   @isocore_ids: Array[Array[Integer]?]
        #   @item_lookahead_sets: Array[Array[Bitmap::bitmap]?]
        #   @incoming: Array[Bitmap::bitmap]

        attr_reader :transitions #: Transitions
        attr_reader :lalr_isocores #: Array[Integer]
        attr_reader :phase_3_lookaheads #: Array[[Array[Bitmap::bitmap], Array[Bitmap::bitmap]]?]

        # @rbs (LalrAutomaton lalr, LookaheadSetFilters filters) -> void
        def initialize(lalr, filters)
          @lalr = lalr
          @filters = filters
          @transitions = Transitions.new(lalr, filters)
          @lalr_count = lalr.states.size
          @phase_3_lookaheads = []
        end

        # Definition 3.45 (split_states)
        #
        # Skip transitions to states without annotations. Track isocores in
        # creation order (Definitions 3.36-3.37) and record which states have
        # received their first lookahead sets (Definition 3.41).
        #
        # @rbs () -> bool
        def split_states
          count = @lalr_count
          @lalr_isocores = Array.new(count) { |i| i }
          @isocore_ids = []
          @item_lookahead_sets = []
          @incoming = []
          bounds = nil #: LookaheadsRecomputed?
          stack = [] #: Array[Integer]
          @transitions.each_source do |main|
            syms = @transitions.transition_symbols(@lalr_isocores[main])
            next if syms.empty?

            i = 0
            size = syms.size
            while i < size
              merged = compute_state(main, i)
              if merged
                recomputed = (bounds ||= LookaheadsRecomputed.new(@lalr))
                recomputed.advance(main, syms[i])
                propagate_merged_lookaheads(merged, stack, recomputed)
              end
              i += 1
            end
          end
          @lalr_isocores.size > @lalr_count
        end

        # Whether an isocore of the state of the ID was created.
        #
        # @rbs (Integer id) -> bool
        def split_state?(id)
          isocore_ids = @isocore_ids[@lalr_isocores[id]]
          !isocore_ids.nil? && isocore_ids.size > 1
        end

        # Creates the new states and changes the destinations of transitions.
        #
        # @rbs () -> void
        def apply
          states = @lalr.states
          id = @lalr_count
          while id < @lalr_isocores.size
            states << states[@lalr_isocores[id]].core_copy(id)
            id += 1
          end
          @transitions.apply(@lalr_isocores)

          complete = @filters.complete_lookahead_set_filters
          @isocore_ids.each_with_index do |isocore_ids, lalr_isocore|
            next unless isocore_ids && isocore_ids.size > 1

            filters = complete[lalr_isocore] || raise
            isocores = isocore_ids.map do |member|
              sets = @filters.kernel_lookahead_sets(lalr_isocore, @item_lookahead_sets[member] || raise)
              @phase_3_lookaheads[member] = [filters, sets]
              states[member]
            end
            core_state = states[lalr_isocore]
            isocores.each do |state|
              state.ielr_isocores = isocores
              state.lalr_isocore = core_state
            end
          end
        end

        private

        # Definition 3.47 (compute_state)
        #
        # @rbs (Integer state, Integer index) -> Integer?
        def compute_state(state, index)
          source_isocore = @lalr_isocores[state]
          dest = @transitions.destination(state, index)
          lalr_isocore = @lalr_isocores[dest]
          # Copy only when a state takes its first lookahead sets. Merges create their own arrays.
          incoming = @incoming
          @filters.propagate_lookaheads(@item_lookahead_sets[state], source_isocore, lalr_isocore, incoming)
          # The original state is always the first candidate.
          return nil if dest == lalr_isocore && @item_lookahead_sets[dest] == incoming

          isocore_ids = (@isocore_ids[lalr_isocore] ||= [lalr_isocore])

          # Definition 3.47, lines 3-10. The first compatible isocore wins.
          isocore_ids.each do |candidate|
            current = @item_lookahead_sets[candidate]
            unless current
              @item_lookahead_sets[candidate] = incoming.dup
              return nil
            end

            next unless current == incoming || @filters.is_compatible?(current, lalr_isocore, incoming)

            # Definition 3.47, lines 24-26.
            @transitions.redirect(state, index, candidate) if dest != candidate
            return nil if current == incoming
            return merge_lookaheads(candidate, incoming) ? candidate : nil
          end

          @transitions.redirect(state, index, add_isocore(lalr_isocore, incoming.dup))
          nil
        end

        # Definition 3.46 (merge_lookaheads), lines 10-15. Visit successors
        # depth first with an explicit stack so long rules cannot exhaust Ruby's stack.
        #
        # @rbs (Integer merged, Array[Integer] stack, LookaheadsRecomputed recomputed) -> void
        def propagate_merged_lookaheads(merged, stack, recomputed)
          position = 0
          while true
            merged_isocore = @lalr_isocores[merged]
            syms = @transitions.transition_symbols(merged_isocore)
            bound = recomputed.first_unrecomputed_symbol(merged_isocore)
            if position < syms.size && (bound.nil? || syms[position] < bound)
              child = compute_state(merged, position)
              if child
                stack.push(merged, position + 1)
                merged = child
                position = 0
              else
                position += 1
              end
              next
            end
            break if stack.empty?

            position = stack.pop #: Integer
            merged = stack.pop #: Integer
          end
        end

        # Definition 3.47 (compute_state), lines 13-19
        #
        # @rbs (Integer lalr_isocore, Array[Bitmap::bitmap] item_lookahead_sets) -> Integer
        def add_isocore(lalr_isocore, item_lookahead_sets)
          id = @lalr_isocores.size
          @lalr_isocores[id] = lalr_isocore
          (@isocore_ids[lalr_isocore] || raise) << id
          @item_lookahead_sets[id] = item_lookahead_sets
          @transitions.copy(lalr_isocore, id)
          id
        end

        # Definition 3.46 (merge_lookaheads), lines 1-9
        #
        # Return true when new lookaheads need to be propagated by compute_state.
        #
        # @rbs (Integer state, Array[Bitmap::bitmap] incoming) -> bool
        def merge_lookaheads(state, incoming)
          item_lookahead_sets = @item_lookahead_sets[state] || raise

          size = item_lookahead_sets.size
          i = 0
          i += 1 while i < size && incoming[i] & ~item_lookahead_sets[i] == 0
          return false if i == size

          @item_lookahead_sets[state] = Array.new(size) { |k| item_lookahead_sets[k] | incoming[k] }
          true
        end
      end
    end
  end
end
