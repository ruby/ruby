# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # An annotation of an inadequacy (a token on which a state has two or more
      # actions) tells, for each action, the kernel items whose lookahead sets make
      # the action possible. Almost all annotations have one such action, and the
      # other actions are always possible. Whether two contexts of a state agree on
      # such an annotation depends only on these kernel items and the token: the
      # action is possible in both contexts or in none of them. Which inadequacy it
      # is does not matter.
      #
      # So these annotations are kept as "lanes": a set of kernel items of a state
      # with the tokens which reach it. The tokens of all inadequacies are propagated
      # to predecessors at once as bitmaps.
      #
      # Most of the tokens are in the lookahead set of the kernel item whatever the
      # context is, like an operator after an operand. They are the same in all
      # isocores of a state, so they can not make a difference between contexts,
      # and their lanes end there. See AlwaysLookaheads.
      #
      # Annotations with two or more actions which depend on the context, like the
      # ones of most reduce/reduce conflicts, keep their full contribution matrices
      # and are propagated one by one.
      #
      # Section 3.4 (Phase 2). Propagate lanes and full contribution matrices.
      class AnnotationLists
        # @rbs!
        #   @symbols: Array[Grammar::Symbol]
        #   @manifestation_count: Integer
        #   @annotation_keys: Hash[[Integer, Integer, contribution_matrix], bool]
        #   @annotation_queue: Array[[Integer, InadequacyManifestation, contribution_matrix]]
        #   @sr_unstable: Hash[Integer, Bitmap::bitmap]?
        #   @lalr: LalrAutomaton

        attr_reader :lalr_reductions #: Hash[State, Array[State::Action::Reduce]]
        attr_reader :annotation_lists #: Array[Array[[InadequacyManifestation, contribution_matrix]]?]
        attr_reader :constants #: Array[Array[Bitmap::bitmap]?]
        attr_reader :lanes #: Lanes

        # Whether a predecessor item may not track a token which a kernel item of its
        # successor tracks. Phase 3 then computes the token only in part. This happens
        # when an annotation is split-stable at the predecessor and is discarded, and
        # when a lane or a row has two or more kernel items and the predecessor always
        # gives the token to one of them, so the others do not track it.
        attr_reader :partial_lookaheads #: bool

        # @rbs (LalrAutomaton lalr) -> void
        def initialize(lalr)
          @lalr = lalr
          always = AlwaysLookaheads.new(lalr)
          @lanes = Lanes.new(always)
          @symbols = lalr.grammar.symbols
          @manifestation_count = 0
          @annotation_lists = []
          @annotation_keys = {}
          @annotation_queue = []
          @sr_unstable = nil
          @partial_lookaheads = false
          @constants = always.constants
          @lalr_reductions = {}
          @lalr_reductions.compare_by_identity
        end

        # @rbs () -> bool
        def compute
          annotate_manifestations
          return false if @lanes.empty? && @annotation_queue.empty?

          compute_annotation_lists
          true
        end

        private

        # Definitions 3.27 (inadequacy_lists) and 3.30 (annotate_manifestation)
        #
        # Annotate each inadequacy as soon as its actions are known.
        #
        # @rbs () -> void
        def annotate_manifestations
          @lalr.states.each do |state|
            reduces = state.reduces
            next if reduces.empty?

            if reduces.size == 1
              bits = reduces[0].look_ahead_bits
              next unless bits
              bits &= state.term_bits
              next if bits == 0

              @lalr_reductions[state] = reduces.map(&:dup)
              annotate_shift_reduce(state, reduces[0], bits)
              next
            end

            # Tokens which two or more actions are possible on, and the ones of two or more reductions.
            seen = state.term_bits
            conflicted = 0
            seen_reduces = 0
            shared = 0
            reduces.each do |reduce|
              bits = reduce.look_ahead_bits
              next unless bits
              conflicted |= seen & bits
              seen |= bits
              shared |= seen_reduces & bits
              seen_reduces |= bits
            end
            next if conflicted == 0

            @lalr_reductions[state] = reduces.map(&:dup)

            # A shift and a reduction.
            alone = conflicted & ~shared
            if alone != 0
              reduces.each do |reduce|
                bits = reduce.look_ahead_bits
                next unless bits
                bits &= alone
                annotate_shift_reduce(state, reduce, bits) if bits != 0
              end
            end
            annotate_reductions(state, shared) if shared != 0
          end
        end

        # Definition 3.30 (annotate_manifestation) and Observation 3.34 (Useless Inadequacy Annotations)
        #
        # Annotations of the tokens on which the state shifts or reduces by a rule.
        # The reduction can win or make the token an error only by precedence. The
        # annotation of a token is split-stable and discarded when the shift wins.
        #
        # @rbs (State state, State::Action::Reduce reduce, Bitmap::bitmap tokens) -> void
        def annotate_shift_reduce(state, reduce, tokens)
          item = reduce.item
          prec = item.rule.precedence
          return unless prec

          tokens &= (@sr_unstable ||= shift_reduce_unstable)[prec.precedence] || 0
          return if tokens == 0

          if item.position == 0
            # An empty rule is reduced when the token follows the nonterminal.
            always_follows, follow_kernel_items = @lalr.goto_dependencies(state, item.lhs_num)
            tokens &= ~always_follows
            return if tokens == 0

            each_lhs_contribution(state, follow_kernel_items, tokens) do |contributions, contributed|
              @lanes.add_tokens(state.id, contributions, contributed)
            end
          else
            @lanes.add_tokens(state.id, reduction_contributions(state, item), tokens)
          end
        end

        # Tokens which a reduction of the precedence wins against or makes errors, for each precedence.
        #
        # @rbs () -> Hash[Integer, Bitmap::bitmap]
        def shift_reduce_unstable
          tokens = {} #: Hash[Integer, Bitmap::bitmap]
          reducing = {} #: Hash[Integer, Bitmap::bitmap]
          symbols = @symbols
          term_count = @lalr.grammar.terms.size
          i = 0
          while i < term_count
            prec = symbols[i].precedence
            if prec
              level = prec.precedence
              tokens[level] = (tokens[level] || 0) | 1 << i
              reducing[level] = (reducing[level] || 0) | 1 << i if prec.type == :left || prec.type == :nonassoc
            end
            i += 1
          end
          unstable = {} #: Hash[Integer, Bitmap::bitmap]
          lower = 0
          tokens.keys.sort!.each do |level|
            unstable[level] = lower | (reducing[level] || 0)
            lower |= tokens[level]
          end
          unstable
        end

        # Definitions 3.30 (annotate_manifestation) and 3.31 (compute_lhs_contributions)
        #
        # Annotations of the tokens which two or more reductions are possible on.
        #
        # @rbs (State state, Bitmap::bitmap tokens) -> void
        def annotate_reductions(state, tokens)
          reduces = state.reduces
          term_bits = state.term_bits
          while tokens != 0
            bit = tokens & -tokens
            tokens ^= bit
            token = bit.bit_length - 1

            shift = term_bits & bit != 0
            rules = [] #: Array[Grammar::Rule]
            contribution_matrix = [] #: contribution_matrix
            contribution_matrix << -1 if shift
            reduces.each do |reduce|
              bits = reduce.look_ahead_bits
              next unless bits && bits & bit != 0

              item = reduce.item
              rules << item.rule
              if item.position == 0
                always_follows, follow_kernel_items = @lalr.goto_dependencies(state, item.lhs_num)
                if always_follows & bit != 0
                  contribution_matrix << -1
                else
                  value = 0
                  each_lhs_contribution(state, follow_kernel_items, bit) { |c, _| value = c }
                  contribution_matrix << value
                end
              else
                contribution_matrix << reduction_contributions(state, item)
              end
            end

            inadequacy = InadequacyManifestation.new(@manifestation_count, token, shift ? @symbols[token].precedence : nil, shift, rules)
            next if inadequacy.split_stable_dominance?(contribution_matrix)

            conditional = contribution_matrix.count { |c| c != -1 }
            if conditional == 1 && contribution_matrix.size > 1
              # The other actions are always possible.
              @lanes.add_tokens(state.id, contribution_matrix.find { |c| c != -1 } || raise, bit)
            else
              @manifestation_count += 1
              add_annotation(state.id, inadequacy, contribution_matrix)
            end
          end
        end

        # Definition 3.30 (annotate_manifestation), nonempty reductions
        #
        # Kernel items which contribute to the reduction of the item, as a bitmap of
        # their indexes: the items at the end of the rules which are equal to the rule
        # of the item (Grammar::Rule#==).
        #
        # @rbs (State state, State::Item item) -> Integer
        def reduction_contributions(state, item)
          rule = item.rule
          bits = 0
          bit = 1
          state.kernels.each do |kernel|
            bits |= bit if kernel.equal?(item) || (kernel.next_num < 0 && kernel.rule == rule)
            bit <<= 1
          end
          bits
        end

        # Definition 3.31 (compute_lhs_contributions), after excluding always_follows
        #
        # Yields the kernel items of `follow_kernel_items` whose lookahead sets have a token, for
        # each group of the tokens which have the same ones.
        #
        # @rbs (State state, Integer follow_kernel_items, Bitmap::bitmap tokens) { (Integer, Bitmap::bitmap) -> void } -> void
        def each_lhs_contribution(state, follow_kernel_items, tokens)
          return if follow_kernel_items == 0

          lookaheads = @lalr.lookaheads
          node = lookaheads.kernel_node(state, 0)
          if follow_kernel_items & (follow_kernel_items - 1) == 0
            tokens &= lookaheads.value(node + follow_kernel_items.bit_length - 1)
            yield follow_kernel_items, tokens if tokens != 0
            return
          end

          groups = { 0 => tokens } #: Hash[Integer, Bitmap::bitmap]
          Bitmap.each(follow_kernel_items) do |index|
            value = lookaheads.value(node + index)
            bit = 1 << index
            divided = {} #: Hash[Integer, Bitmap::bitmap]
            groups.each do |contributions, group|
              inside = group & value
              divided[contributions | bit] = inside if inside != 0
              outside = group ^ inside
              divided[contributions] = outside if outside != 0
            end
            groups = divided
          end
          groups.each do |contributions, group|
            yield contributions, group if contributions != 0
          end
        end

        # Definition 3.29 (annotation_lists)
        #
        # Adds an annotation to the state unless the state has the same one.
        #
        # @rbs (Integer state_id, InadequacyManifestation inadequacy, contribution_matrix contribution_matrix) -> void
        def add_annotation(state_id, inadequacy, contribution_matrix)
          key = [state_id, inadequacy.id, contribution_matrix] #: [Integer, Integer, contribution_matrix]
          return if @annotation_keys[key]

          @annotation_keys[key] = true
          (@annotation_lists[state_id] ||= []) << [inadequacy, contribution_matrix]
          @annotation_queue << [state_id, inadequacy, contribution_matrix]
        end

        # Definition 3.29 (annotation_lists)
        #
        # Propagate both representations to predecessors until no annotation is added.
        #
        # @rbs () -> void
        def compute_annotation_lists
          @lanes.each_pending do |id, contributions, tokens|
            annotate_lane_predecessors(id, contributions, tokens)
          end
          while (annotation = @annotation_queue.pop)
            annotate_predecessors(annotation[0], annotation[1], annotation[2])
          end
        end

        # Definition 3.32 (annotate_predecessor), for tokens sharing a lane
        #
        # @rbs (Integer id, Integer contributions, Bitmap::bitmap tokens) -> void
        def annotate_lane_predecessors(id, contributions, tokens)
          kernels = @lalr.states[id].kernels

          nterm = -1
          if contributions & (contributions - 1) == 0
            kernel = kernels[contributions.bit_length - 1]
            if kernel.position == 1
              nterm = kernel.lhs_num
              tokens = @lanes.unpropagated_tokens(id, nterm, tokens)
              return if tokens == 0
            end
          end

          @lalr.kernel_preds[id]&.each do |pred|
            annotate_lane_predecessor(kernels, contributions, pred, tokens)
          end

          list = @lalr.closure_preds[id]
          return unless list

          i = 0
          size = list.size
          while i < size
            sc = list[i] #: State::SharedClosure
            ci = list[i + 1] #: Integer
            i += 2
            if nterm >= 0
              annotate_closure_lane(sc, ci, nterm, tokens)
              next
            end

            sym = sc.syms[ci]
            overridden = sc.impure[ci]
            sc.states.each do |pred|
              next if overridden && @lalr.own_syms(pred).include?(sym)
              annotate_lane_predecessor(kernels, contributions, pred, tokens)
            end
          end
        end

        # Definition 3.32 (annotate_predecessor), for one predecessor of a lane
        #
        # @rbs (Array[State::Item] kernels, Integer contributions, State pred, Bitmap::bitmap tokens) -> void
        def annotate_lane_predecessor(kernels, contributions, pred, tokens)
          lane_dependencies(kernels, contributions, pred) do |always, items|
            remaining = tokens & ~always
            @partial_lookaheads = true if remaining != tokens && contributions & (contributions - 1) != 0
            return if remaining == 0

            each_lhs_contribution(pred, items, remaining) do |pred_contributions, contributed|
              @lanes.add_tokens(pred.id, pred_contributions, contributed)
            end
          end
        end

        # Definition 3.32 (annotate_predecessor), for a shared closure after the first symbol
        #
        # @rbs (State::SharedClosure sc, Integer ci, Integer nterm, Bitmap::bitmap tokens) -> void
        def annotate_closure_lane(sc, ci, nterm, tokens)
          # In states without dependencies only closure_reads follows the nonterminal.
          info = @lalr.goto_follows(sc, nterm)
          rest = tokens & ~info.closure_reads
          return if rest == 0

          overridden = sc.impure[ci]
          rest = info.unpropagated_tokens(rest) unless overridden
          return if rest == 0
          sym = sc.syms[ci]
          info.dependencies.each do |id, (follows, follow_kernel_items)|
            remaining = rest & ~follows
            next if remaining == 0

            pred = @lalr.states[id]
            next if overridden && @lalr.own_syms(pred).include?(sym)

            each_lhs_contribution(pred, follow_kernel_items, remaining) do |pred_contributions, contributed|
              @lanes.add_tokens(id, pred_contributions, contributed)
            end
          end
        end

        # Definition 3.32 (annotate_predecessor)
        #
        # Return the tokens always present and the predecessor items contributing the rest.
        #
        # @rbs [T] (Array[State::Item] kernels, Integer contributions, State pred) { (Bitmap::bitmap, Integer) -> T } -> T
        def lane_dependencies(kernels, contributions, pred)
          always = 0
          follow_kernel_items = 0
          Bitmap.each(contributions) do |index|
            kernel = kernels[index]
            if kernel.position == 1
              tokens, items = @lalr.goto_dependencies(pred, kernel.lhs_num)
              always |= tokens
              follow_kernel_items |= items
            else
              pred_index = @lalr.previous_item_index(pred, kernel)
              follow_kernel_items |= 1 << pred_index if pred_index
            end
          end
          yield always, follow_kernel_items
        end

        # Definition 3.32 (annotate_predecessor), for a full contribution matrix
        #
        # @rbs (Integer state_id, InadequacyManifestation inadequacy, contribution_matrix contribution_matrix) -> void
        def annotate_predecessors(state_id, inadequacy, contribution_matrix)
          state = @lalr.states[state_id]
          kernels = state.kernels
          bit = 1 << inadequacy.token
          lookaheads = @lalr.lookaheads

          each_predecessor(state) do |pred|
            propagates = false
            node = lookaheads.kernel_node(pred, 0)
            pred_contribution_matrix = contribution_matrix.map do |bits|
              next bits if bits <= 0

              lane_dependencies(kernels, bits, pred) do |always, items|
                if always & bit != 0
                  @partial_lookaheads = true if bits & (bits - 1) != 0
                  next -1
                end

                value = 0
                Bitmap.each(items) do |index|
                  value |= 1 << index if lookaheads.value(node + index) & bit != 0
                end
                propagates = true if value != 0
                value
              end
            end
            # Observation 3.33 (Simple Split-Stable Dominance)
            next unless propagates
            if inadequacy.split_stable_dominance?(pred_contribution_matrix)
              @partial_lookaheads = true
              next
            end

            add_annotation(pred.id, inadequacy, pred_contribution_matrix)
          end
        end

        # Definition 3.15 (Predecessors)
        #
        # @rbs (State state) { (State) -> void } -> void
        def each_predecessor(state)
          id = state.id
          if (preds = @lalr.kernel_preds[id])
            preds.each { |pred| yield pred }
          end
          list = @lalr.closure_preds[id]
          return unless list

          i = 0
          size = list.size
          while i < size
            sc = list[i] #: State::SharedClosure
            ci = list[i + 1] #: Integer
            i += 2
            sym = sc.syms[ci]
            overridden = sc.impure[ci]
            sc.states.each do |pred|
              yield pred unless overridden && @lalr.own_syms(pred).include?(sym)
            end
          end
        end
      end
    end
  end
end
