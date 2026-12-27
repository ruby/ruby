# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Definitions 3.38–3.43. Compare contexts using only the slots that can affect an action.
      class LookaheadSetFilters
        # @rbs!
        #   @states: Array[State]
        #   @accept_number: Integer
        #   @annotation_lists: Array[Array[[InadequacyManifestation, contribution_matrix]]?]
        #   @constants: Array[Array[Bitmap::bitmap]?]
        #   @slot_of: Array[Array[Integer]?]
        #   @slot_keys: Array[Array[Integer]?]
        #   @slot_masks: Array[Array[Bitmap::bitmap]?]
        #   @lane_slots: Array[Array[Integer]?]
        #   @lane_tokens: Array[Array[Bitmap::bitmap]?]
        #   @partial_lookaheads: bool
        #   @lalr: LalrAutomaton

        attr_reader :lookahead_set_filters #: Array[Array[Bitmap::bitmap]?]

        # @rbs (LalrAutomaton lalr) -> void
        def initialize(lalr)
          @lalr = lalr
          @states = lalr.states
          @accept_number = lalr.grammar.accept_symbol.number
        end

        # Definition 3.38 (lookahead_set_filters)
        #
        # Precompute the slots used by is_compatible? (Definition 3.43).
        # Returns false if no state has an annotation which depends on the context.
        #
        # Kernel items after the first symbol of rules of the same left-hand side get
        # the same lookahead set from a predecessor, the follow set of the transition
        # by the nonterminal, so they share a "slot" of lookahead sets.
        #
        # @rbs (AnnotationLists annotations) -> bool
        def compute(annotations)
          @constants = annotations.constants
          @annotation_lists = annotations.annotation_lists
          @partial_lookaheads = annotations.partial_lookaheads
          lookahead_set_filters = [] #: Array[Array[Bitmap::bitmap]?]
          states = @states

          annotations.lanes.each do |state_id, contributions, tokens|
            list = (lookahead_set_filters[state_id] ||= Array.new(states[state_id].kernels.size, 0))
            Bitmap.each(contributions) { |index| list[index] |= tokens }
          end

          @annotation_lists.each_with_index do |list_entries, state_id|
            next unless list_entries

            list = (lookahead_set_filters[state_id] ||= Array.new(states[state_id].kernels.size, 0))
            list_entries.each do |inadequacy, contribution_matrix|
              bit = 1 << inadequacy.token
              contribution_matrix.each do |bits|
                Bitmap.each(bits) { |index| list[index] |= bit }
              end
            end
          end

          # The tokens which are always in the lookahead set of a kernel item are not
          # tracked: an action which the kernel item contributes to is always possible.
          @constants.each_with_index do |constants, state_id|
            next unless constants && (list = lookahead_set_filters[state_id])

            constants.each_with_index { |tokens, index| list[index] &= ~tokens if tokens != 0 }
          end

          return false unless compute_slots(lookahead_set_filters)

          compute_lane_slots(annotations)
          true
        end

        # Definition 3.40 (propagate_lookaheads)
        #
        # Compute the successor's filtered lookahead sets, one per slot.
        #
        # @rbs (Array[Bitmap::bitmap]? item_lookahead_sets, Integer source_isocore, Integer lalr_isocore, Array[Bitmap::bitmap] incoming) -> void
        def propagate_lookaheads(item_lookahead_sets, source_isocore, lalr_isocore, incoming)
          keys = @slot_keys[lalr_isocore] || raise
          masks = @slot_masks[lalr_isocore] || raise
          pred = @states[source_isocore]
          sc = pred.shared_closure
          # Whether lookahead sets of kernel items of the state can have a token.
          tracked = item_lookahead_sets || @constants[source_isocore]
          size = keys.size
          incoming.clear
          j = 0
          while j < size
            key = keys[j]
            if key >= 0
              info = @lalr.goto_follows(sc || raise, key)
              incoming << (compute_goto_follow_set(info, item_lookahead_sets, source_isocore, tracked) & masks[j])
            elsif tracked
              kernel = @states[lalr_isocore].kernels[-1 - key]
              incoming << (kernel_lookaheads(item_lookahead_sets, source_isocore, @lalr.predecessor_item_index(pred, kernel)) & masks[j])
            else
              incoming << 0
            end
            j += 1
          end
        end

        # Definition 3.43 (is_compatible)
        #
        # @rbs (Array[Bitmap::bitmap] item_lookahead_sets, Integer lalr_isocore, Array[Bitmap::bitmap] incoming) -> bool
        def is_compatible?(item_lookahead_sets, lalr_isocore, incoming)
          # The action of a lane is possible in both contexts or in none of them.
          if (lanes = @lane_slots[lalr_isocore])
            tokens = @lane_tokens[lalr_isocore] || raise
            i = 0
            size = lanes.size
            while i < size
              slots = lanes[i]
              if slots & (slots - 1) == 0
                k = slots.bit_length - 1
                difference = item_lookahead_sets[k] ^ incoming[k]
              else
                difference = lane_lookahead_difference(slots, item_lookahead_sets, incoming)
              end
              return false if difference & tokens[i] != 0
              i += 1
            end
          end

          if (annotations = @annotation_lists[lalr_isocore])
            current = kernel_lookahead_sets(lalr_isocore, item_lookahead_sets)
            coming = kernel_lookahead_sets(lalr_isocore, incoming)
            annotations.each do |inadequacy, contribution_matrix|
              a = inadequacy.dominant_contribution(contribution_matrix, current)
              next if a.nil?
              b = inadequacy.dominant_contribution(contribution_matrix, coming)
              return false unless b.nil? || a == b
            end
          end
          true
        end

        # Lookahead sets of the kernel items of a state of the core, from the ones of slots.
        #
        # @rbs (Integer lalr_isocore, Array[Bitmap::bitmap] item_lookahead_sets) -> Array[Bitmap::bitmap]
        def kernel_lookahead_sets(lalr_isocore, item_lookahead_sets)
          slots = @slot_of[lalr_isocore] || raise
          lookahead_set_filters = @lookahead_set_filters[lalr_isocore] || raise
          constants = @constants[lalr_isocore]
          Array.new(slots.size) do |index|
            value = constants ? constants[index] : 0
            slot = slots[index]
            value |= item_lookahead_sets[slot] & lookahead_set_filters[index] if slot >= 0
            value
          end
        end

        # The tokens of lookahead_set_filters which the lookahead sets of Phase 3 have
        # in full: the predecessor items which they come from track them too, always
        # have them or never have them. See AnnotationLists#partial_lookaheads.
        # Splitting does not depend on the other tokens, but reports show them.
        #
        # @rbs () -> Array[Array[Bitmap::bitmap]?]
        def complete_lookahead_set_filters
          return @lookahead_set_filters unless @partial_lookaheads

          complete = @lookahead_set_filters.map { |list| list&.dup }
          changed = true
          while changed
            changed = false
            complete.each_with_index do |list, state_id|
              next unless list

              @states[state_id].kernels.each_with_index do |kernel, index|
                tokens = list[index]
                next if tokens == 0

                tokens = complete_incoming_tokens(complete, state_id, kernel, tokens)
                next if tokens == list[index]

                list[index] = tokens
                changed = true
              end
            end
          end
          complete
        end

        private

        # The tokens of `tokens` which reach the kernel item in full from every predecessor.
        #
        # @rbs (Array[Array[Bitmap::bitmap]?] complete, Integer state_id, State::Item kernel, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def complete_incoming_tokens(complete, state_id, kernel, tokens)
          preds = @lalr.kernel_preds[state_id]
          if kernel.position > 1
            preds&.each do |pred|
              tokens = complete_kernel_tokens(complete, pred, @lalr.predecessor_item_index(pred, kernel), tokens)
            end
            return tokens
          end
          nterm = kernel.lhs_num
          # Nothing follows the accept symbol.
          return tokens if nterm == @accept_number

          preds&.each do |pred|
            always, follow_kernel_items = @lalr.goto_dependencies(pred, nterm)
            tokens &= always | complete_follow_tokens(complete, pred, follow_kernel_items, tokens & ~always)
          end
          list = @lalr.closure_preds[state_id]
          return tokens unless list

          i = 0
          size = list.size
          while i < size
            sc = list[i] #: State::SharedClosure
            ci = list[i + 1] #: Integer
            i += 2
            sym = sc.syms[ci]
            overridden = sc.impure[ci]
            # States without dependencies contribute only closure_reads.
            @lalr.goto_follows(sc, nterm).dependencies.each do |id, (always, follow_kernel_items)|
              next if follow_kernel_items == 0

              pred = @states[id]
              next if overridden && @lalr.own_syms(pred).include?(sym)

              tokens &= always | complete_follow_tokens(complete, pred, follow_kernel_items, tokens & ~always)
            end
          end
          tokens
        end

        # @rbs (Array[Array[Bitmap::bitmap]?] complete, State pred, Integer follow_kernel_items, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def complete_follow_tokens(complete, pred, follow_kernel_items, tokens)
          Bitmap.each(follow_kernel_items) { |index| tokens = complete_kernel_tokens(complete, pred, index, tokens) }
          tokens
        end

        # The tokens of `tokens` which the lookahead set of the kernel item of the
        # predecessor has in full in Phase 3, or never has.
        #
        # @rbs (Array[Array[Bitmap::bitmap]?] complete, State pred, Integer index, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def complete_kernel_tokens(complete, pred, index, tokens)
          constants = @constants[pred.id]
          known = constants ? constants[index] : 0
          list = complete[pred.id]
          known |= list[index] if list
          return tokens if tokens & ~known == 0

          lookaheads = @lalr.lookaheads
          tokens & (known | ~lookaheads.value(lookaheads.kernel_node(pred, index)))
        end

        # @rbs (Array[Array[Bitmap::bitmap]?] lookahead_set_filters) -> bool
        def compute_slots(lookahead_set_filters)
          slot_of = [] #: Array[Array[Integer]?]
          slot_keys = [] #: Array[Array[Integer]?]
          slot_masks = [] #: Array[Array[Bitmap::bitmap]?]
          any = false
          lookahead_set_filters.each_with_index do |list, state_id|
            next unless list

            slots = Array.new(list.size, -1)
            keys = [] #: Array[Integer]
            masks = [] #: Array[Bitmap::bitmap]
            groups = {} #: Hash[Integer, Integer]
            kernels = @states[state_id].kernels
            index = 0
            size = list.size
            while index < size
              filter = list[index]
              if filter != 0
                kernel = kernels[index]
                if kernel.position > 1
                  slots[index] = keys.size
                  keys << -1 - index
                  masks << filter
                elsif (nterm = kernel.lhs_num) != @accept_number
                  # Nothing follows the accept symbol.
                  if (slot = groups[nterm])
                    masks[slot] |= filter
                  else
                    slot = groups[nterm] = keys.size
                    keys << nterm
                    masks << filter
                  end
                  slots[index] = slot
                end
              end
              index += 1
            end
            if keys.empty?
              lookahead_set_filters[state_id] = nil
              next
            end
            any = true
            slot_of[state_id] = slots
            slot_keys[state_id] = keys
            slot_masks[state_id] = masks
          end
          @lookahead_set_filters = lookahead_set_filters
          return false unless any

          @slot_of = slot_of
          @slot_keys = slot_keys
          @slot_masks = slot_masks
          true
        end

        # @rbs (AnnotationLists annotations) -> void
        def compute_lane_slots(annotations)
          # The action of a lane is possible when a token is in the lookahead sets of its slots.
          lane_slots = [] #: Array[Array[Integer]?]
          lane_tokens = [] #: Array[Array[Bitmap::bitmap]?]
          checks = [] #: Array[Hash[Integer, Bitmap::bitmap]?]
          annotations.lanes.each do |state_id, contributions, tokens|
            slots = @slot_of[state_id]
            next unless slots

            constants = @constants[state_id]
            set = 0
            Bitmap.each(contributions) do |index|
              slot = slots[index]
              set |= 1 << slot if slot >= 0
              tokens &= ~constants[index] if constants
            end
            next if set == 0 || tokens == 0

            hash = (checks[state_id] ||= {})
            hash[set] = (hash[set] || 0) | tokens
          end
          checks.each_with_index do |hash, state_id|
            next unless hash

            lane_slots[state_id] = hash.keys
            lane_tokens[state_id] = hash.values
          end
          @lane_slots = lane_slots
          @lane_tokens = lane_tokens
        end

        # Definition 3.39 (compute_goto_follow_set)
        #
        # @rbs (GotoFollows info, Array[Bitmap::bitmap]? item_lookahead_sets, Integer source_isocore, Array[Bitmap::bitmap]? tracked) -> Bitmap::bitmap
        def compute_goto_follow_set(info, item_lookahead_sets, source_isocore, tracked)
          value, follow_kernel_items = info.for_state(source_isocore)
          return value unless tracked

          while follow_kernel_items != 0
            bit = follow_kernel_items & -follow_kernel_items
            value |= kernel_lookaheads(item_lookahead_sets, source_isocore, bit.bit_length - 1)
            follow_kernel_items ^= bit
          end
          value
        end

        # The lookahead set of the kernel item of the state, as far as it is tracked,
        # with the tokens which are always in it.
        #
        # @rbs (Array[Bitmap::bitmap]? item_lookahead_sets, Integer lalr_isocore, Integer index) -> Bitmap::bitmap
        def kernel_lookaheads(item_lookahead_sets, lalr_isocore, index)
          constants = @constants[lalr_isocore]
          value = constants ? constants[index] : 0
          if item_lookahead_sets && (slot = (@slot_of[lalr_isocore] || raise)[index]) >= 0
            value |= item_lookahead_sets[slot] & (@lookahead_set_filters[lalr_isocore] || raise)[index]
          end
          value
        end

        # A lane with multiple contributing slots takes their union in each context.
        #
        # @rbs (Integer slots, Array[Bitmap::bitmap] item_lookahead_sets, Array[Bitmap::bitmap] incoming) -> Bitmap::bitmap
        def lane_lookahead_difference(slots, item_lookahead_sets, incoming)
          current = 0
          propagated = 0
          Bitmap.each(slots) do |index|
            current |= item_lookahead_sets[index]
            propagated |= incoming[index]
          end
          current ^ propagated
        end
      end
    end
  end
end
