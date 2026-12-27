# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Reachability
      # Share derivations: even a small grammar can have an exponentially long shortest word.
      class Word
        attr_reader :length #: Integer

        # @rbs (Integer? token, ?Word? left, ?Word? right) -> void
        def initialize(token, left = nil, right = nil)
          @token, @left, @right = token, left, right
          @length = token ? 1 : (left ? left.length : 0) + (right ? right.length : 0)
        end

        # @rbs (Word suffix) -> Word
        def append(suffix)
          return suffix if length.zero?
          return self if suffix.length.zero?
          Word.new(nil, self, suffix)
        end

        # @rbs () { () -> void } -> Array[Integer]
        def tokens(&check_time)
          result = [] #: Array[Integer]
          todo = [self] #: Array[Word]
          until todo.empty?
            check_time.call
            word = todo.pop or raise
            if word.token
              result << word.token
            elsif word.left && word.right
              todo << word.right << word.left
            end
          end
          result
        end

        protected

        attr_reader :token #: Integer?
        attr_reader :left, :right #: Word?
      end
    end
  end
end
