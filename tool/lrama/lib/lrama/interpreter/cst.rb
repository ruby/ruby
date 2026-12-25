# rbs_inline: enabled
# frozen_string_literal: true

require_relative "cst/leaf"
require_relative "cst/node"

module Lrama
  class Interpreter
    class CST
      # @rbs!
      #   type element = Node | Leaf

      # @rbs (show_midrule: bool) -> void
      def initialize(show_midrule:)
        @show_midrule = show_midrule
        @stack = [] #: Array[element]
      end

      # @rbs (Event::t event) -> void
      def record(event)
        case event
        when Event::Shift
          @stack << Leaf.new(event.token, event.position)
        when Event::Reduce
          children = @stack.pop(event.rule.rhs.length)
          children.reject! { |child| child.symbol.midrule? } unless @show_midrule
          @stack << Node.new(event.rule.lhs, event.rule, children)
        end
      end

      # @rbs () -> Node
      def root
        # The accept rule shifts EOF after the start symbol without reducing.
        node = @stack.fetch(-2)
        raise "missing start symbol in CST" unless node.is_a?(Node)
        node
      end
    end
  end
end
