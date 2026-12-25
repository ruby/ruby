# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Definitions 3.16, 3.20 and 3.24 for one shared closure and nonterminal.
      class GotoFollows
        # @rbs!
        #   @default: [Bitmap::bitmap, Integer]
        #   @propagated: Bitmap::bitmap

        attr_reader :closure_reads #: Bitmap::bitmap
        attr_reader :dependencies #: Hash[Integer, [Bitmap::bitmap, Integer]]
        attr_reader :always_follows #: Bitmap::bitmap

        # @rbs (State::SharedClosure sc, Bitmap::bitmap closure_reads, Hash[Integer, [Bitmap::bitmap, Integer]] dependencies) -> void
        def initialize(sc, closure_reads, dependencies)
          @closure_reads = closure_reads
          @dependencies = dependencies
          @propagated = 0
          @default = [closure_reads, 0]

          # States without dependencies contribute only closure_reads.
          always = dependencies.size < sc.states.size ? closure_reads : -1
          dependencies.each_value { |value, _| always &= value }
          @always_follows = always
        end

        # @rbs (Integer id) -> [Bitmap::bitmap, Integer]
        def for_state(id)
          @dependencies.fetch(id, @default)
        end

        # Definition 3.32. Each lane token needs to reach the whole closure only once.
        #
        # @rbs (Bitmap::bitmap tokens) -> Bitmap::bitmap
        def unpropagated_tokens(tokens)
          remaining = tokens & ~@propagated
          @propagated |= remaining
          remaining
        end
      end
    end
  end
end
