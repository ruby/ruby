# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Section 3.6 (Phase 4). Solve only reductions affected by splitting.
      class ReductionLookaheads
        # @rbs!
        #   @bases: Array[Integer?]
        #   @values: Array[Bitmap::bitmap]
        #   @relation: Array[Array[Integer]?]
        #   @built: Array[bool]
        #   @states: Array[State]
        #   @lookaheads: Lookaheads
        #   @accept_number: Integer
        #   @lalr_isocores: Array[Integer]
        #   @lalr: LalrAutomaton
        #   @isocores: Isocores

        # @rbs (LalrAutomaton lalr, Isocores isocores) -> void
        def initialize(lalr, isocores)
          @lalr = lalr
          @states = lalr.states
          @lookaheads = lalr.lookaheads
          @accept_number = lalr.grammar.accept_symbol.number
          @isocores = isocores
          @lalr_isocores = isocores.lalr_isocores
        end

        # Section 3.6 (Phase 4, Compute reduction lookaheads)
        #
        # Computes the lookahead sets of LALR of the states which have isocores, on
        # the automaton whose states are split.
        #
        # The lookahead set of a kernel item of a state is the union of the ones
        # which its predecessors give (see Lookaheads). The contexts in which the
        # parser reaches a state of LALR are divided among its isocores, and
        # nothing changes for a state without isocores: its lookahead sets are
        # the union for the same contexts as before. So only the lookahead sets of
        # the states with isocores are solved, as a Digraph of their kernel
        # items, and the ones of other states are constants.
        #
        # @rbs () -> Hash[Integer, Array[Bitmap::bitmap]]
        def compute
          states = @states
          lalr_isocores = @lalr_isocores
          count = lalr_isocores.size
          # The first node of each state with isocores.
          bases = @bases = Array.new(count)
          node_states = [] #: Array[Integer]
          node_count = 0
          id = 0
          while id < count
            if @isocores.split_state?(id)
              bases[id] = node_count
              size = states[lalr_isocores[id]].kernels.size
              node_count += size
              size.times { node_states << id }
            end
            id += 1
          end

          # Predecessors of the states with isocores.
          preds = [] #: Array[Array[Integer]?]
          @isocores.transitions.each_annotated_state_predecessor do |source, dests|
            dests.each do |dest|
              (preds[dest] ||= []) << source if bases[dest]
            end
          end

          roots = reduction_lookahead_nodes(bases)
          # Edges are made only for the nodes which the reductions depend on.
          values = @values = Array.new(node_count, 0)
          relation = @relation = Array.new(node_count)
          built = @built = Array.new(node_count, false)
          stack = roots.dup
          while (node = stack.pop)
            next if built[node]

            id = node_states[node]
            build_look_ahead_nodes(id, node - bases[id], preds[id] || EMPTY)
            successors = relation[node]
            successors&.each { |successor| stack << successor unless built[successor] }
          end
          Digraph.compute_bitmaps(relation, values, roots)

          look_aheads = {} #: Hash[Integer, Array[Bitmap::bitmap]]
          bases.each_with_index do |base, id|
            next unless base
            isocore = states[lalr_isocores[id]]
            next if isocore.reduces.empty? || (isocore.reduces.size == 1 && isocore.term_bits == 0)

            look_aheads[id] = isocore.reduces.map do |reduce|
              reduction_lookahead(isocore, reduce.item, base, values)
            end
          end
          look_aheads
        end

        private

        # Section 3.6. An empty reduction depends on the kernel items that
        # contribute to the goto follow set for its left-hand side.
        #
        # @rbs (Array[Integer?] bases) -> Array[Integer]
        def reduction_lookahead_nodes(bases)
          roots = [] #: Array[Integer]
          bases.each_with_index do |base, id|
            next unless base
            isocore = @states[@lalr_isocores[id]]
            next if isocore.reduces.empty? || (isocore.reduces.size == 1 && isocore.term_bits == 0)

            isocore.reduces.each do |reduce|
              item = reduce.item
              if item.position == 0
                bits = @lalr.goto_dependencies(isocore, item.lhs_num)[1]
                while bits != 0
                  bit = bits & -bits
                  roots << base + bit.bit_length - 1
                  bits ^= bit
                end
              else
                roots << base + isocore.kernel_indices.fetch(item)
              end
            end
          end
          roots
        end

        # Section 3.6. Read the completed kernel item or the goto follow set.
        #
        # @rbs (State isocore, State::Item item, Integer base, Array[Bitmap::bitmap] values) -> Bitmap::bitmap
        def reduction_lookahead(isocore, item, base, values)
          return values[base + isocore.kernel_indices.fetch(item)] unless item.position == 0

          value, bits = @lalr.goto_dependencies(isocore, item.lhs_num)
          while bits != 0
            bit = bits & -bits
            value |= values[base + bit.bit_length - 1]
            bits ^= bit
          end
          value
        end

        # Sets the edges and the constant part of the lookahead set of the kernel
        # item of a state with isocores. Kernel items after the first symbol of
        # rules of the same left-hand side have the same ones, and are set at once.
        #
        # @rbs (Integer id, Integer index, Array[Integer] sources) -> void
        def build_look_ahead_nodes(id, index, sources)
          bases = @bases
          states = @states
          lookaheads = @lookaheads
          lalr_isocores = @lalr_isocores
          base = bases[id] || raise
          kernels = states[lalr_isocores[id]].kernels
          kernel = kernels[index]
          @built[base + index] = true
          value = 0
          successors = nil #: Array[Integer]?

          if kernel.position > 1
            sources.each do |source|
              pred = states[lalr_isocores[source]]
              pred_index = @lalr.previous_item_index(pred, kernel) || raise
              if (pred_base = bases[source])
                (successors ||= Array.new) << pred_base + pred_index
              else
                value |= lookaheads.value(lookaheads.kernel_node(pred, pred_index))
              end
            end
            @values[base + index] = value
            @relation[base + index] = successors
            return
          end

          nterm = kernel.lhs_num
          return if kernel.position < 1 || nterm == @accept_number

          info = nil #: GotoFollows?
          closure = nil #: State::SharedClosure?
          sources.each do |source|
            pred_isocore = lalr_isocores[source]
            pred = states[pred_isocore]
            sc = pred.shared_closure || raise
            unless sc.equal?(closure)
              closure = sc
              info = @lalr.goto_follows(sc, nterm)
            end
            always, follow_kernel_items = (info || raise).for_state(pred_isocore)
            value |= always
            next if follow_kernel_items == 0

            pred_base = bases[source]
            pred_node = pred_base || lookaheads.kernel_node(pred, 0)
            while follow_kernel_items != 0
              bit = follow_kernel_items & -follow_kernel_items
              node = pred_node + bit.bit_length - 1
              if pred_base
                (successors ||= Array.new) << node
              else
                value |= lookaheads.value(node)
              end
              follow_kernel_items ^= bit
            end
          end

          kernels.each_with_index do |other, i|
            next unless other.position == 1 && other.lhs_num == nterm

            @built[base + i] = true
            @values[base + i] = value
            @relation[base + i] = successors
          end
        end
      end
    end
  end
end
