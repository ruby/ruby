# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Counterexamples
    class Derivation
      # @rbs!
      #   @item: State::Item
      #   @left: Derivation?

      attr_reader :item  #: State::Item
      attr_reader :left  #: Derivation?
      attr_accessor :right #: Derivation?

      # @rbs (State::Item item, Derivation? left) -> void
      def initialize(item, left)
        @item = item
        @left = left
      end

      # @rbs () -> ::String
      def to_s
        "#<Derivation(#{item.display_name})>"
      end
      alias :inspect :to_s

      # @rbs () -> Array[String]
      def render_strings_for_report
        result = [] #: Array[String]
        _render_for_report(self, 0, result, 0)
        result.map(&:rstrip)
      end

      # @rbs () -> String
      def render_for_report
        render_strings_for_report.join("\n")
      end

      # @rbs () ?{ (Grammar::Symbol, Array[String]) -> void } -> Array[String]
      def render_symbols_for_example(&block)
        _render_symbols_for_example(self, true, &block)
      end

      # @rbs () -> bool
      def expands_lookahead?
        node = self #: Derivation?
        while node
          return true if node.right&.left
          node = node.left
        end
        false
      end

      private

      # @rbs (Derivation derivation, Integer offset, Array[String] strings, Integer index) -> Integer
      def _render_for_report(derivation, offset, strings, index)
        item = derivation.item
        if strings[index]
          strings[index] << " " * (offset - strings[index].length)
        else
          strings[index] = " " * offset
        end
        str = strings[index]
        str << "#{item.rule_id}: #{item.symbols_before_dot.map(&:display_name).join(" ")} "

        if derivation.left
          len = str.length
          str << "#{item.next_sym.display_name}"
          length = _render_for_report(derivation.left, len, strings, index + 1)
          # I want String#ljust!
          str << " " * (length - str.length) if length > str.length
        else
          str << " • #{item.symbols_after_dot.map(&:display_name).join(" ")} "
          return str.length
        end

        if derivation.right&.left
          left = derivation.right&.left #: Derivation
          length = _render_for_report(left, str.length, strings, index + 1)
          str << "#{item.symbols_after_dot[1..-1].map(&:display_name).join(" ")} " # steep:ignore
          str << " " * (length - str.length) if length > str.length
        elsif item.next_next_sym
          str << "#{item.symbols_after_dot[1..-1].map(&:display_name).join(" ")} " # steep:ignore
        end

        return str.length
      end

      # @rbs (Derivation derivation, bool mark_conflict) ?{ (Grammar::Symbol, Array[String]) -> void } -> Array[String]
      def _render_symbols_for_example(derivation, mark_conflict, &block)
        item = derivation.item
        result = [] #: Array[String]
        if mark_conflict
          item.symbols_before_dot.each { |symbol| result << Counterexamples.symbol_name(symbol) }
        end

        tail = item.symbols_after_dot
        if derivation.left
          result.concat(_render_symbols_for_example(derivation.left, mark_conflict, &block))
          if (right = derivation.right&.left)
            result.concat(_render_symbols_for_example(right, false))
            tail = tail.drop(2)
          else
            tail = tail.drop(1)
          end
        elsif mark_conflict
          result << "•"
        end

        tail.each { |symbol| result << Counterexamples.symbol_name(symbol) }
        yield item.lhs, result if block_given?
        result
      end
    end
  end
end
