# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Codegen
      # A logical register is a capture endpoint in an NFA thread. A DFA row
      # only needs the endpoints that a later edge may read before overwriting.
      class CaptureRegisters
        # @rbs!
        #   @tags: Integer
        #   @stride: Integer

        attr_reader :slots #: Integer

        # @rbs (Integer count, Array[Dfa::transition] transitions, Array[Array[Integer]] outgoing, Integer stride) -> void
        def initialize(count, transitions, outgoing, stride)
          @tags = 2 * count
          @stride = stride
          @transitions = transitions
          live = Array.new(outgoing.size) { {} } #: Array[Hash[Integer, Integer]]
          unless count.zero?
            loop do
              changed = false
              outgoing.each_with_index.reverse_each do |edges, row|
                before = live.fetch(row).size
                edges.each do |id|
                  sources(transitions.fetch(id), live) do |value|
                    live.fetch(row)[value] = 0 if value >= 0
                  end
                end
                changed ||= live.fetch(row).size != before
              end
              break unless changed
            end
          end
          @registers = live.map { |regs| regs.keys.sort.each_with_index.to_h }
          @slots = @registers.map(&:size).max || 0
        end

        # The accepting capture endpoints come first, followed by the number
        # of live registers in the destination row and their sources. Source 0
        # means this frame, 1 the following frame and 2+n physical register n.
        # @rbs (Integer row, Integer id) -> Array[Integer]
        def program(row, id)
          return [0] if @tags.zero?
          edge = @transitions.fetch(id)
          dest = edge.first
          values = [] #: Array[Integer]
          sources(edge, @registers) do |value|
            values << (value < 0 ? -value - 1 : 2 + @registers.fetch(row).fetch(value))
          end
          values.insert(edge.last ? @tags : 0, dest < 0 ? 0 : @registers.fetch(dest).size)
        end

        private

        # @rbs (Dfa::transition edge, Array[Hash[Integer, Integer]] live) { (Integer) -> void } -> void
        def sources(edge, live)
          dest, moves, accept = edge
          @tags.times { |tag| yield source(accept, tag) } if accept
          if dest >= 0
            live.fetch(dest).keys.each do |slot|
              thread, tag = slot.divmod(@stride)
              yield source(moves.fetch(thread), tag)
            end
          end
        end

        # @rbs (Dfa::move move, Integer tag) -> Integer
        def source(move, tag)
          thread, writes = move
          value = writes.fetch(tag, tag)
          value < 0 ? value : thread * @stride + value
        end
      end
    end
  end
end
