# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Reductions
      # @rbs (GrammarView view, Automaton graph, Syntax::Parser::expression expr, Integer tail) -> void
      def initialize(view, graph, expr, tail)
        @view, @graph, @tail = view, graph, tail
        inner = Automaton.new(view, graph.warnings)
        entry = inner.compile(expr, 0, true)
        @redgraph = view.redgraph
        @targets = inner.exact_matches(entry, @redgraph.targets)
        graph.warnings << "reduction pattern matches no possible reduction" if @targets.none?
        @live = @redgraph.viable(@targets)
        @pending, @pops, @queue = {}, {}, []
      end

      # @rbs () -> Integer
      def build
        entry = dispatch(nil, @live[nil])
        @queue.each do |lhs, domain, branches|
          @redgraph.nodes.fetch(lhs).each do |state, cell|
            children = [] #: Array[Integer]
            accepts = cell.targets.any? { |target, mask| @targets[target] && (domain & mask) != 0 }
            children << @tail if accepts
            cell.reductions.each do |count, sym, allowed|
              mask = domain & allowed & @live[sym]
              next if mask.zero?
              pc = dispatch(sym, mask)
              count.times { pc = @pops[pc] ||= @graph.add(:consume, nil, pc) }
              children << pc
            end
            branches[state] = children.uniq unless children.empty?
          end
        end
        entry
      end

      private

      # @rbs (Integer? lhs, Integer la) -> Integer
      def dispatch(lhs, la)
        la = @redgraph.canonical(lhs, la)
        @pending[[lhs, la]] ||= begin
          branches = {} #: Hash[Integer, Array[Integer]]
          @queue << [lhs, la, branches]
          @graph.add(:dispatch, branches)
        end
      end
    end
  end
end
