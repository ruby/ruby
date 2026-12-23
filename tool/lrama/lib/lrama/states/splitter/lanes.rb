# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Section 3.4. Group tokens by state and contributing kernel items.
      class Lanes
        # @rbs!
        #   @node_ids: Array[Hash[Integer, Integer]?]
        #   @node_states: Array[Integer]
        #   @node_contributions: Array[Integer]
        #   @reach: Array[Bitmap::bitmap]
        #   @pending: Array[Bitmap::bitmap]
        #   @queue: Array[Integer]
        #   @lane_done: Array[Hash[Integer, Bitmap::bitmap]?]
        #   @always: AlwaysLookaheads

        # @rbs (AlwaysLookaheads always) -> void
        def initialize(always)
          @always = always
          @node_ids = []
          @node_states = []
          @node_contributions = []
          @reach = []
          @pending = []
          @queue = []
          @lane_done = []
        end

        # @rbs () -> bool
        def empty?
          @node_states.empty?
        end

        # Adds tokens to the lane of the kernel items of the state.
        #
        # @rbs (Integer state_id, Integer contributions, Bitmap::bitmap tokens) -> void
        def add_tokens(state_id, contributions, tokens)
          ids = @node_ids[state_id]
          node = ids && ids[contributions]
          tokens &= ~@reach[node] if node
          return if tokens == 0

          if contributions & (contributions - 1) == 0
            tokens = @always.variable_tokens(state_id, contributions.bit_length - 1, tokens)
            return if tokens == 0
          end

          unless node
            node = (@node_ids[state_id] ||= {})[contributions] = @node_states.size
            @node_states << state_id
            @node_contributions << contributions
            @reach << 0
            @pending << 0
          end
          @reach[node] |= tokens
          @queue << node if @pending[node] == 0
          @pending[node] |= tokens
        end

        # Definition 3.29. Clear the pending set before visiting predecessors
        # so a cycle can queue this lane again with newly reached tokens.
        #
        # @rbs () { (Integer, Integer, Bitmap::bitmap) -> void } -> void
        def each_pending
          while (node = @queue.pop)
            tokens = @pending[node]
            @pending[node] = 0
            yield @node_states[node], @node_contributions[node], tokens
          end
        end

        # Items after the first symbol of rules with the same left-hand side
        # propagate through the same goto in each predecessor.
        #
        # @rbs (Integer id, Integer nterm, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def unpropagated_tokens(id, nterm, tokens)
          done = (@lane_done[id] ||= {})
          seen = done[nterm] || 0
          done[nterm] = seen | tokens
          tokens & ~seen
        end

        # @rbs () { (Integer, Integer, Bitmap::bitmap) -> void } -> void
        def each
          @node_states.each_with_index do |state_id, node|
            yield state_id, @node_contributions[node], @reach[node]
          end
        end
      end
    end
  end
end
