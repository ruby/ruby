# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      class Comparator
        # @rbs (Graph old_graph, Graph new_graph, Matching matching, ?lookaheads: bool) -> void
        def initialize(old_graph, new_graph, matching, lookaheads: true)
          @old_graph = old_graph
          @new_graph = new_graph
          @matching = matching
          @lookaheads = lookaheads
        end

        # @rbs () -> Result
        def compare
          states = compare_states
          summary = Summary.new(old_states: @old_graph.states.size, new_states: @new_graph.states.size,
                                by_status: states.group_by(&:status).transform_values(&:size),
                                by_match_kind: @matching.kinds.values.group_by(&:itself).transform_values(&:size),
                                old_conflicts: conflict_counts(@old_graph), new_conflicts: conflict_counts(@new_graph))
          Result.new(old_meta: @old_graph.meta, new_meta: @new_graph.meta, summary: summary, states: states,
                     rules: difference(@old_graph.rules, @new_graph.rules),
                     symbols: difference(@old_graph.symbols.map(&:name), @new_graph.symbols.map(&:name)))
        end

        private

        # @rbs () -> Array[StateDiff]
        def compare_states
          old_nodes = @old_graph.states_by_id
          new_to_old = @matching.pairs.invert
          split = @matching.split.to_set
          states = @new_graph.states.sort_by(&:id).map do |node|
            if (old_id = new_to_old[node.id])
              changes = compare_nodes(old_nodes.fetch(old_id), node)
              StateDiff.new(old_id: old_id, new_id: node.id, match_kind: @matching.kinds.fetch(old_id),
                            status: changes.empty? ? :unchanged : :changed, changes: changes)
            else
              StateDiff.new(new_id: node.id, status: split.include?(node.id) ? :split : :added, changes: {})
            end
          end
          merged = @matching.merged.to_set
          (@matching.unmatched_old + @matching.merged).sort.each do |id|
            states << StateDiff.new(old_id: id, status: merged.include?(id) ? :merged : :removed, changes: {})
          end
          states
        end

        # @rbs (Node old_node, Node new_node) -> change
        def compare_nodes(old_node, new_node)
          changes = {} #: change
          if old_node.accessing_symbol != new_node.accessing_symbol
            changes[:accessing_symbol] = { old: old_node.accessing_symbol, new: new_node.accessing_symbol }
          end
          changes[:kernel] = difference(old_node.kernel, new_node.kernel) if old_node.kernel != new_node.kernel
          transitions = compare_transitions(old_node.transitions, new_node.transitions)
          changes[:transitions] = transitions unless transitions.empty?
          if old_node.reductions != new_node.reductions
            reductions = compare_reductions(old_node.reductions, new_node.reductions)
            changes[:reductions] = reductions unless reductions.empty?
          end
          if old_node.default_reduction != new_node.default_reduction
            changes[:default_reduction] = { old: old_node.default_reduction, new: new_node.default_reduction }
          end
          if old_node.conflicts != new_node.conflicts
            old_conflicts = old_node.conflict_entries
            new_conflicts = new_node.conflict_entries
            changes[:conflicts] = difference(old_conflicts, new_conflicts) unless old_conflicts == new_conflicts
          end
          if old_node.resolutions != new_node.resolutions
            changes[:resolutions] = difference(old_node.resolutions.map(&:to_h), new_node.resolutions.map(&:to_h))
          end
          changes
        end

        # @rbs [T] (Array[T] old, Array[T] current) -> differences[T]
        def difference(old, current)
          { added: current - old, removed: old - current }
        end

        # @rbs (Array[Transition] old, Array[Transition] current) -> Array[change]
        def compare_transitions(old, current)
          old_edges = old.map { |edge| [edge.symbol, edge] }.to_h
          new_edges = current.map { |edge| [edge.symbol, edge] }.to_h
          (old_edges.keys | new_edges.keys).sort.map do |symbol|
            a = old_edges[symbol]
            b = new_edges[symbol]
            if !a && b
              { symbol: symbol, change: :added, new_to: b.to }
            elsif a && !b
              { symbol: symbol, change: :removed, old_to: a.to }
            elsif a && b
              edge = { symbol: symbol, old_to: a.to, new_to: b.to } #: change
              if @matching.pairs[a.to] != b.to
                edge[:change] = :retargeted
              end
              if a.selected != b.selected
                edge[:change] ||= :selection_changed
                edge[:old_selected] = a.selected
                edge[:new_selected] = b.selected
              end
              if a.kind != b.kind
                edge[:change] ||= :kind_changed
                edge[:old_kind] = a.kind
                edge[:new_kind] = b.kind
              end
              edge if edge.key?(:change)
            end
          end.compact
        end

        # @rbs (Array[Reduction] old, Array[Reduction] current) -> Array[change]
        def compare_reductions(old, current)
          old_rules = old.map { |reduce| [reduce.rule, reduce] }.to_h
          new_rules = current.map { |reduce| [reduce.rule, reduce] }.to_h
          (old_rules.keys | new_rules.keys).sort.map do |rule|
            a = old_rules[rule]
            b = new_rules[rule]
            entry = { rule: rule } #: change
            entry[:change] = :added unless a
            entry[:change] = :removed unless b
            # An unconditional reduction has no comparable token set.
            if @lookaheads && (!a || !b || (a.lookahead && b.lookahead))
              if a&.lookahead != b&.lookahead
                entry[:lookahead] = difference(Array(a&.lookahead), Array(b&.lookahead))
              end
              if a&.selected != b&.selected
                entry[:selected] = difference(Array(a&.selected), Array(b&.selected))
              end
            end
            if entry.size > 1
              entry[:change] ||= :changed
              entry
            end
          end.compact
        end

        # @rbs (Graph graph) -> counts
        def conflict_counts(graph)
          sr = rr = 0
          graph.states.each do |node|
            next if node.conflicts.empty?
            shifts, reductions = node.conflicts.partition { |c| c.type == :shift_reduce }
            sr += shifts.flat_map(&:symbols).uniq.size
            rr += reductions.flat_map { |c| c.symbols.map { |symbol| [symbol, c.rules.fetch(1)] } }.uniq.size
          end
          { shift_reduce: sr, reduce_reduce: rr }
        end
      end
    end
  end
end
