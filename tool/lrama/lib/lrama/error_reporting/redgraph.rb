# rbs_inline: enabled
# frozen_string_literal: true

require_relative "redgraph/cell"

module Lrama
  module ErrorReporting
    # A cell starts at a real frame, optionally after a goto. The top of
    # the simulated stack is known until a reduction pops this real frame.
    class Redgraph
      # @rbs!
      #   type frame = Integer | Array[Integer]

      attr_reader :nodes #: Hash[Integer?, Hash[Integer, Cell]]
      attr_reader :targets #: Array[Array[frame]]

      # @rbs (GrammarView view) -> void
      def initialize(view)
        @view = view
        @all = (1 << view.term_count) - 1
        @targets = []
        @indices = {} #: Hash[Array[frame], Integer]
        @nodes = Hash.new { |h, lhs| h[lhs] = {} }
        @predecessors = {} #: Hash[Integer, Hash[Integer?, Integer]]
        @canonical = Hash.new { |h, key| h[key] = {} }
        view.gotos.each_with_index do |gotos, state|
          @nodes[nil][state] = close([state])
          gotos.each { |lhs, target| @nodes[lhs][state] = close([state, target]) }
        end
        @nodes.each do |lhs, cells|
          cells.each_value do |cell|
            cell.reductions.each do |_, symbol, mask|
              edges = @predecessors[symbol] ||= Hash.new(0)
              edges[lhs] |= mask
            end
          end
        end
        @covers = covering_lookaheads
      end

      # Discard paths that cannot reach any target of this particular pattern.
      # @rbs (Array[bool] targets) -> Hash[Integer?, Integer]
      def viable(targets)
        live = Hash.new(0)
        @nodes.each do |lhs, cells|
          domain = 0
          cells.each_value do |cell|
            cell.targets.each { |target, mask| domain |= mask if targets[target] }
          end
          live[lhs] = domain unless domain.zero?
        end
        queue = live.keys
        queue.each do |symbol|
          parents = @predecessors[symbol]
          next unless parents
          parents.each do |lhs, allowed|
            added = live[symbol] & allowed & ~live[lhs]
            next if added.zero?
            live[lhs] |= added
            queue << lhs
          end
        end
        live
      end

      # A possible lookahead can be dropped when another lookahead permits
      # every reduction path and every intermediate target it permits.
      # @rbs (Integer? lhs, Integer mask) -> Integer
      def canonical(lhs, mask)
        @canonical[lhs][mask] ||= begin
          remaining, maximal = mask, 0
          covers = @covers.fetch(lhs)
          until remaining.zero?
            bit = remaining & -remaining
            remaining ^= bit
            maximal |= bit if (covers[bit.bit_length - 1] & (remaining | maximal)).zero?
          end
          maximal
        end
      end

      private

      # @rbs () -> Hash[Integer?, Array[Integer]]
      def covering_lookaheads
        covers = {} #: Hash[Integer?, Array[Integer]]
        @nodes.each do |lhs, cells|
          domains = {} #: Hash[Integer, bool]
          cells.each_value do |cell|
            cell.targets.each_value { |m| domains[m] = true unless m == @all }
            cell.reductions.each { |_, _, m| domains[m] = true unless m == @all }
          end
          sup = Array.new(@view.term_count, @all)
          domains.each_key do |domain|
            each_bit(domain) { |t| sup[t] &= domain }
          end
          covers[lhs] = sup
        end
        queue = covers.keys
        queued = queue.map { |lhs| [lhs, true] }.to_h
        queue.each do |symbol|
          queued.delete(symbol)
          parents = @predecessors[symbol]
          next unless parents
          parents.each do |lhs, allowed|
            changed = false
            sup = covers.fetch(lhs)
            each_bit(allowed) do |t|
              overlap = sup[t] & covers.fetch(symbol)[t]
              if overlap != sup[t]
                sup[t] = overlap
                changed = true
              end
            end
            if changed && !queued[lhs]
              queued[lhs] = true
              queue << lhs
            end
          end
        end
        covers
      end

      # @rbs (Integer mask) { (Integer) -> void } -> void
      def each_bit(mask)
        until mask.zero?
          bit = mask & -mask
          yield bit.bit_length - 1
          mask ^= bit
        end
      end

      # @rbs (Array[Integer] stack) -> Cell
      def close(stack)
        targets = Hash.new(0)
        reductions = Hash.new(0)
        work = [[stack, @all]]
        base = stack.size - 1
        until work.empty?
          frames, mask = work.pop
          target = @indices[frames] ||= begin
            @targets << frames
            @targets.size - 1
          end
          mask &= ~targets[target]
          next if mask.zero?
          targets[target] |= mask
          @view.reductions.fetch([*frames.last].last).each do |lhs, size, allowed|
            remaining = allowed & mask
            next if remaining.zero?
            kept = frames.size - size
            if kept <= 0
              reductions[[1 - kept, lhs]] |= remaining
            else
              prefix = frames.take(kept)
              dest = @view.gotos.fetch([*prefix.last].last)[lhs]
              next unless dest
              stack = prefix + [dest]
              # One lookahead allows one reduction per state. If a state recurs
              # above itself, the frames between them repeat without end, so an
              # inner array stands for zero or more copies of them.
              first = (base...kept).find { |i| prefix[i] == dest }
              if first
                next if prefix.any?(Array)
                stack = prefix.take(first + 1) + [stack.drop(first + 1)]
              end
              work << [stack, remaining]
            end
          end
        end
        Cell.new(targets, reductions.map { |(count, lhs), mask| [count, lhs, mask] })
      end
    end
  end
end
