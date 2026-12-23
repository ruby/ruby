# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    # Each state is an ordered set of NFA threads. Its edges also specify
    # where each thread's capture registers come from after the transition.
    class Dfa
      # @rbs!
      #   type move = [Integer, Automaton::writes]
      #   type transition = [Integer, Array[move], move?]

      attr_reader :rows #: Array[Hash[Integer, Integer]]
      attr_reader :register_count #: Integer
      attr_reader :transitions #: Array[transition]

      # Follow the LR automaton backwards while building the rows. Only frames
      # that can lie below each other get a cell. Without this restriction, a
      # reduction followed by `_*` can need millions of rows.
      # @rbs (Automaton graph, Integer entry, GrammarView view) -> void
      def initialize(graph, entry, view)
        @graph = graph
        @register_count = graph.register_count
        entry = graph.compact(entry)
        @rows = []
        @transitions = [[-1, [], nil]]
        @transition_ids = { @transitions.first => 0 }
        @subsets = [[entry]]
        @ids = { @subsets.first => 0 }
        classes = graph.alphabet(view.state_count)
        predecessors = view.stack_predecessors
        seen = [view.stack_tops]
        queue = [[0, view.stack_tops]] #: Array[[Integer, Integer]]
        queue.each do |row, mask|
          cells = @rows[row] ||= {}
          pending = Hash.new(0) #: Hash[Integer, Integer]
          classes.each do |members|
            states = Bitmap.to_array(members & mask)
            next if states.empty?
            id = transition(@subsets.fetch(row), states.fetch(0))
            dest = @transitions.fetch(id).first
            states.each do |state|
              cells[state] = id
              pending[dest] |= predecessors.fetch(state) if dest >= 0
            end
          end
          pending.each do |dest, states|
            added = states & ~(seen[dest] || 0)
            next if added.zero?
            seen[dest] = (seen[dest] || 0) | added
            queue << [dest, added]
          end
        end
      end

      # @rbs (Array[Integer] stack, Integer count) -> [Integer, Array[Array[Integer]]]?
      def match(stack, count)
        registers = [Array.new(@register_count, -1)]
        row = 0
        best = nil #: [Integer, Array[Array[Integer]]]?
        (stack.size - 1).downto(0) do |i|
          row, moves, accept = edge(row, stack.fetch(i))
          if accept
            saved = transfer(registers, accept, i)
            best = [stack.size - 1 - i, saved.take(2 * count).each_slice(2).to_a]
          end
          break if row < 0
          registers = moves.map { |move| transfer(registers, move, i) }
        end
        best
      end

      # @rbs (Integer row, Integer state) -> [Integer, bool]
      def advance(row, state)
        dest, _, accept = edge(row, state)
        [dest, !accept.nil?]
      end

      # A symbol consumes one frame, then accepts without inspecting the
      # next one. Encode failure, zero frames and one frame as 0, 1 and 2.
      # @rbs () -> Hash[Integer, Integer]?
      def shifted_lengths
        @rows.fetch(0).transform_values do |id|
          dest, _, accept = @transitions.fetch(id)
          length = accept ? 1 : 0
          if dest >= 0
            next_edges = @rows.fetch(dest).values.uniq
            return unless next_edges.size == 1
            finish, _, accepted = @transitions.fetch(next_edges.fetch(0))
            return if finish >= 0
            length = 2 if accepted
          end
          length
        end
      end

      private

      # @rbs (Integer row, Integer state) -> transition
      def edge(row, state)
        @transitions.fetch(@rows.fetch(row).fetch(state))
      end

      # @rbs (Array[Array[Integer]] registers, move move, Integer i) -> Array[Integer]
      def transfer(registers, move, i)
        source, writes = move
        previous = registers.fetch(source)
        values = previous.dup
        writes.each { |tag, from| values[tag] = from < 0 ? i - from - 1 : previous.fetch(from) }
        values
      end

      # @rbs (Array[Integer] threads, Integer state) -> Integer
      def transition(threads, state)
        next_threads = [] #: Array[Integer]
        moves = [] #: Array[move]
        accept = nil #: move?
        @graph.step(threads, state) do |pc, source, writes|
          unless pc
            accept = [source, writes]
            unless @graph.ordered
              moves.clear
              next_threads.clear
            end
            break
          end
          next if next_threads.include?(pc)
          moves << [source, writes]
          next_threads << pc
        end
        return 0 if next_threads.empty? && !accept
        destination = if next_threads.empty?
                        -2
                      else
                        @ids[next_threads] ||= begin
                          @subsets << next_threads
                          @subsets.size - 1
                        end
                      end
        edge = [destination, moves, accept] #: transition
        @transition_ids[edge] ||= begin
          @transitions << edge
          @transitions.size - 1
        end
      end
    end
  end
end
