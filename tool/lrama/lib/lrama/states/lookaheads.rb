# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    # Computes LALR(1) lookahead sets as lookahead sets of kernel items.
    #
    # Let `L(q, k)` be the lookahead set of a kernel item `k` of a state `q`,
    # and `Follow(p, A)` be the follow set of a nonterminal transition
    # (goto) by `A` from a state `p` of "Efficient Computation of LALR(1)
    # Look-Ahead Sets". Where `pred(q)` are the predecessors of `q`,
    #
    #   L(q, B: X • β)     = ∪ { Follow(p, B)     | p ∈ pred(q) }
    #   L(q, B: α X • β)   = ∪ { L(p, B: α • X β) | p ∈ pred(q) }   (α ≠ ε)
    #
    # and the lookahead set of a reduction is `L(q, B: ω •)`, or `Follow(q, B)`
    # for an empty rule `B: ε`.
    #
    # The includes relation of the paper is divided into the edges inside a
    # state `(p, A) includes (p, B)`, which come from closure items
    # `B: • A γ` with nullable γ, and the edges to other states, which come
    # from kernel items `B: α • A γ` and are the lookahead set of the kernel
    # item. Where `reach(A)` is `A` and the nonterminals which `A` reaches
    # by the edges inside the state, and `Read(r)` is the read set of a
    # transition to a state `r` (it depends only on the destination),
    #
    #   Follow(p, A) = ∪ { Read(goto(p, N)) | N ∈ reach(A) }
    #                ∪ ∪ { L(p, k) | k = B: α • N γ, N ∈ reach(A), γ is nullable }
    #
    # The first part is "always_follows", the second part is the lookahead
    # sets of "follow_kernel_items", and `L` is "item_lookahead_set" of IELR.
    #
    # States of the same closure (State::SharedClosure) have the same edges
    # inside a state, and the transitions which they do not own go to the
    # same state from all of them. So when all states of a
    # closure transit to the same state by `X`, the kernel item `B: X • β`
    # of the destination needs only the union of `Follow(p, B)` of these
    # states. The union is a node of each nonterminal of the closure,
    # connected by the edges inside a state. `Follow(p, B)` of a single state
    # is computed only when the destinations differ, or for reductions of
    # empty rules.
    #
    # All sets are solved at once as a Digraph of these nodes:
    #
    # * the kernel items of every state
    # * the nonterminals of every shared closure
    # * `Follow(p, B)` of a state, created on demand
    class Lookaheads
      # @rbs!
      #   @states: Array[State]
      #   @term_count: Integer
      #   @symbol_count: Integer
      #   @nullable: Array[bool]
      #   @kernel_nodes: Array[Integer]
      #   @reads: Array[Bitmap::bitmap]
      #   @graph: Digraph::Bitmaps
      #   @relation: Array[Array[Integer]?]
      #   @values: Array[Bitmap::bitmap]
      #   @goto_nodes: Hash[Integer, Integer]
      #   @goto_dependencies: Hash[Integer, [Bitmap::bitmap, Bitmap::bitmap]]
      #   @closures: Array[State::SharedClosure]

      attr_reader :values #: Array[Bitmap::bitmap]
      # Shared closures of the states.
      attr_reader :closures #: Array[State::SharedClosure]

      # States must be numbered by their position.
      #
      # @rbs (Array[State] states, Integer term_count, Array[bool] nullable) -> void
      def initialize(states, term_count, nullable)
        @states = states
        @term_count = term_count
        @nullable = nullable
        @symbol_count = nullable.size
        @goto_nodes = {}
        @goto_dependencies = {}
        build
      end

      # Node of the kernel item of the state.
      #
      # @rbs (State state, Integer index) -> Integer
      def kernel_node(state, index)
        @kernel_nodes[state.id] + index
      end

      # Node of `Follow(state, nterm)`.
      #
      # @rbs (State state, Integer nterm) -> Integer
      def goto_node(state, nterm)
        @goto_nodes[state.id * @symbol_count + nterm] ||= begin
          value, kernel_bits = goto_dependencies(state, nterm)
          successors = nil #: Array[Integer]?
          if kernel_bits != 0
            successors = [] #: Array[Integer]
            node = @kernel_nodes[state.id]
            while kernel_bits != 0
              successors << node if kernel_bits & 1 == 1
              kernel_bits >>= 1
              node += 1
            end
          end
          @graph.add(value, successors)
        end
      end

      # What `Follow(state, nterm)` consists of:
      #
      # * the terms which always follow the transition (always_follows of IELR)
      # * the kernel items whose lookahead sets follow the transition, as a
      #   bitmap of the indexes of kernel items (follow_kernel_items of IELR)
      #
      # @rbs (State state, Integer nterm) -> [Bitmap::bitmap, Bitmap::bitmap]
      def goto_dependencies(state, nterm)
        @goto_dependencies[state.id * @symbol_count + nterm] ||= begin
          term_count = @term_count
          reads = @reads
          own_syms = state.own_syms
          own_dests = state.own_dests
          sc = state.shared_closure
          li = sc && sc.nterm_index[nterm]
          value = 0
          kernel_bits = 0
          if sc && li
            resolve_reach(sc) unless sc.reach
            reach = (sc.reach || raise)[li]
            value = (sc.reads || raise)[li]
            i = 0
            size = own_syms.size
            while i < size
              n = own_syms[i]
              value |= reads[own_dests[i].id] if n >= term_count && reach[n] == 1
              i += 1
            end
            bit = 1
            state.kernels.each do |item|
              next_num = item.next_num
              kernel_bits |= bit if next_num >= term_count && reach[next_num] == 1 && item.rest_nullable?
              bit <<= 1
            end
          else
            # Without closure items of the nonterminal, only kernel items transit by it.
            if (i = own_syms.index(nterm))
              value = reads[own_dests[i].id]
            elsif sc && (ci = sc.index[nterm]) && (dest = sc.dests[ci])
              value = reads[dest.id]
            end
            bit = 1
            state.kernels.each do |item|
              kernel_bits |= bit if item.next_num == nterm && item.rest_nullable?
              bit <<= 1
            end
          end
          [value, kernel_bits]
        end
      end

      # Bitmap of the lookahead set of the node. The node is solved on demand.
      #
      # @rbs (Integer node) -> Bitmap::bitmap
      def value(node)
        @graph.solve([node]) unless @graph.solved?(node)
        @values[node]
      end

      # @rbs (Array[Integer] nodes) -> void
      def solve(nodes)
        @graph.solve(nodes)
      end

      # Read set of the transitions to the state.
      #
      # @rbs (State state) -> Bitmap::bitmap
      def read_set(state)
        @reads[state.id]
      end

      # Terms which always follow the transition by the nonterminal in every state
      # of the closure: the union of the read sets of the transitions which only
      # closure items take.
      #
      # @rbs (State::SharedClosure sc, Integer nterm) -> Bitmap::bitmap
      def closure_reads(sc, nterm)
        li = sc.nterm_index[nterm]
        return 0 unless li

        resolve_reach(sc) unless sc.reach
        (sc.reads || raise)[li]
      end

      # Nonterminals which the nonterminal transition reaches by the edges
      # inside the state, as a bitmap of symbol numbers, and the union of
      # the read sets of the transitions which only closure items take.
      #
      # @rbs (State::SharedClosure sc, Integer nterm) -> [Bitmap::bitmap, Bitmap::bitmap]?
      def reach_and_reads(sc, nterm)
        li = sc.nterm_index[nterm]
        return nil unless li

        resolve_reach(sc) unless sc.reach
        [(sc.reach || raise)[li], (sc.reads || raise)[li]]
      end

      private

      # @rbs () -> void
      def build
        states = @states
        term_count = @term_count
        nullable = @nullable

        # Kernel item nodes, terms which states shift and the relation of read sets.
        kernel_nodes = Array.new(states.size)
        reads = Array.new(states.size)
        read_relation = Array.new(states.size)
        closures = [] #: Array[State::SharedClosure]
        node_count = 0
        states.each do |state|
          id = state.id
          kernel_nodes[id] = node_count
          node_count += state.kernels.size

          sc = state.shared_closure
          if sc
            unless sc.owner.equal?(self)
              sc.prepare_look_ahead(self, term_count, nullable)
              closures << sc
            end
            sc.states << state
          end

          successors = read_successors(state, sc)
          reads[id] = state.term_bits
          read_relation[id] = successors unless successors.nil? || successors.empty?
        end
        @kernel_nodes = kernel_nodes
        @closures = closures

        # Read sets: terms which can be shifted after the transition to a state,
        # through nullable nonterminal transitions.
        Digraph.compute_bitmaps(read_relation, reads, 0...states.size)
        @reads = reads

        # Nodes of nonterminals of shared closures follow the kernel item nodes.
        closures.each do |sc|
          sc.node = node_count
          node_count += sc.nterms.size
        end
        relation = Array.new(node_count)
        values = Array.new(node_count, 0)
        @relation = relation
        @values = values
        @graph = Digraph::Bitmaps.new(relation, values)

        closures.each do |sc|
          build_closure_nodes(sc)
        end

        # Kernel items of the destinations of the own transitions of states.
        states.each do |state|
          own_syms = state.own_syms
          next if own_syms.empty?

          kernels = state.kernels
          own_to_items = state.own_to_items
          own_dests = state.own_dests
          node = kernel_nodes[state.id]
          i = 0
          size = own_syms.size
          while i < size
            n = own_syms[i]
            to_items = own_to_items[i]
            dest_node = kernel_nodes[own_dests[i].id]
            # Items from kernel items come first in the same order as the kernel.
            j = 0
            from = node
            kernels.each do |item|
              if item.next_num == n
                (relation[dest_node + j] ||= []) << from
                j += 1
              end
              from += 1
            end
            # The rest are from closure items.
            to_size = to_items.size
            while j < to_size
              (relation[dest_node + j] ||= []) << goto_node(state, to_items[j].lhs_num)
              j += 1
            end
            i += 1
          end
        end
      end

      # Directly readable terminals and destinations reached via nullable
      # nonterminals. Own transitions override the shared closure.
      #
      # @rbs (State state, State::SharedClosure? sc) -> Array[Integer]?
      def read_successors(state, sc)
        bits = sc ? sc.term_bits : 0
        own_syms = state.own_syms
        if own_syms.empty?
          state.term_bits = bits
          return sc&.nullable_dests
        end

        successors = nil #: Array[Integer]?
        own_dests = state.own_dests
        overridden = false
        i = 0
        while i < own_syms.size
          n = own_syms[i]
          if sc && (ci = sc.index[n])
            sc.impure[ci] = true
            overridden = true if @nullable[n]
          end
          if n < @term_count
            bits |= 1 << n
          elsif @nullable[n]
            list = successors || [] #: Array[Integer]
            list << own_dests[i].id
            successors = list
          end
          i += 1
        end
        state.term_bits = bits
        return successors unless sc
        return sc.nullable_dests unless successors
        return successors.concat(sc.nullable_dests) unless overridden

        sc.nullable_indexes.each do |ci|
          successors << (sc.dests[ci] || raise).id unless own_syms.include?(sc.syms[ci])
        end
        successors
      end

      # @rbs (State::SharedClosure sc) -> void
      def build_closure_nodes(sc)
        relation = @relation
        values = @values
        reads = @reads
        kernel_nodes = @kernel_nodes
        term_count = @term_count
        base = sc.node
        lhs_index = sc.nterm_index
        syms = sc.syms
        dests = sc.dests
        states = sc.states

        # Edges inside a state.
        internal = sc.internal
        i = 0
        size = internal.size
        while i < size
          (relation[base + internal[i]] ||= []) << base + internal[i + 1]
          i += 2
        end

        # Read sets of the transitions shared by the states.
        ci = sc.term_count
        size = syms.size
        while ci < size
          if (dest = dests[ci]) && (li = lhs_index[syms[ci]])
            values[base + li] |= reads[dest.id]
          end
          ci += 1
        end

        # Read sets of the own transitions of states, and
        # kernel items whose lookahead sets follow the nonterminal.
        states.each do |state|
          node = kernel_nodes[state.id]
          state.kernels.each do |item|
            n = item.next_num
            if n >= term_count && (li = lhs_index[n]) && item.rest_nullable?
              (relation[base + li] ||= []) << node
            end
            node += 1
          end

          own_syms = state.own_syms
          next if own_syms.empty?

          own_dests = state.own_dests
          i = 0
          size = own_syms.size
          while i < size
            n = own_syms[i]
            if n >= term_count && (li = lhs_index[n])
              values[base + li] |= reads[own_dests[i].id]
            end
            i += 1
          end
        end

        # Kernel items of the destinations of the transitions only by closure items.
        to_items_list = sc.to_items
        impure = sc.impure
        ci = 0
        size = syms.size
        while ci < size
          if (dest = dests[ci])
            dest_node = kernel_nodes[dest.id]
            to_items = to_items_list[ci]
            if impure[ci]
              # Some states transit to other states by the symbol.
              n = syms[ci]
              states.each do |state|
                next if state.own_syms.include?(n)

                j = dest_node
                to_items.each do |item|
                  (relation[j] ||= []) << goto_node(state, item.lhs_num)
                  j += 1
                end
              end
            else
              j = dest_node
              to_items.each do |item|
                (relation[j] ||= []) << base + lhs_index[item.lhs_num]
                j += 1
              end
            end
          end
          ci += 1
        end
      end

      # @rbs (State::SharedClosure sc) -> void
      def resolve_reach(sc)
        lhs_syms = sc.nterms
        size = lhs_syms.size
        shift = @symbol_count
        values = Array.new(size)
        relation = Array.new(size)
        index = sc.index
        dests = sc.dests
        reads = @reads
        li = 0
        while li < size
          sym = lhs_syms[li]
          value = 1 << sym
          if (ci = index[sym]) && (dest = dests[ci])
            value |= reads[dest.id] << shift
          end
          values[li] = value
          li += 1
        end
        internal = sc.internal
        i = 0
        internal_size = internal.size
        while i < internal_size
          (relation[internal[i]] ||= []) << internal[i + 1]
          i += 2
        end
        Digraph.compute_bitmaps(relation, values, 0...size)
        mask = (1 << shift) - 1
        sc.reach = values.map { |value| value & mask }
        sc.reads = values.map { |value| value >> shift }
      end
    end
  end
end
