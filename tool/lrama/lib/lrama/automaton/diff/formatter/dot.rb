# rbs_inline: enabled
# frozen_string_literal: true

require "set"

module Lrama
  module Automaton
    module Diff
      module Formatter
        class Dot
          # @rbs!
          #   type edge = [String, String, String, Symbol]

          # @rbs (Result result, Graph old_graph, Graph new_graph, context: Integer) -> void
          def initialize(result, old_graph, new_graph, context:)
            @states = result.states
            @old_nodes = old_graph.states_by_id
            @new_nodes = new_graph.states_by_id
            @context = context
            @old_ids = {} #: Hash[Integer, String]
            @states.each do |state|
              @old_ids[state.old_id] = node_id(state) if state.old_id
            end
          end

          # @rbs () -> String
          def render
            edges = collect_edges
            visible = visible_nodes(edges)
            lines = ["digraph diff {", "  node [shape=box];"]
            @states.each do |state|
              id = node_id(state)
              next unless visible.include?(id)

              node = state.new_id ? @new_nodes.fetch(state.new_id) : @old_nodes.fetch(state.old_id)
              label = ["#{state.old_id || '-'} → #{state.new_id || '-'}", *node.kernel].map { |s| escape(s) }.join("\\l")
              lines << %(  #{id} [label="#{label}\\l"#{style(state.status)}];)
            end
            edges.each do |from, to, symbol, change|
              next unless visible.include?(from) && visible.include?(to)

              lines << %(  #{from} -> #{to} [label="#{escape(symbol)}"#{style(change)}];)
            end
            (lines << "}").join("\n") + "\n"
          end

          private

          # @rbs (StateDiff state) -> String
          def node_id(state)
            state.new_id ? "n#{state.new_id}" : "o#{state.old_id}"
          end

          # @rbs () -> Array[edge]
          def collect_edges
            edges = [] #: Array[edge]
            @states.each do |state|
              from = node_id(state)
              changes = {} #: Hash[String, Symbol]
              state.changes[:transitions]&.each { |entry| changes[entry.fetch(:symbol)] = entry.fetch(:change) }
              if state.new_id
                @new_nodes.fetch(state.new_id).transitions.each do |transition|
                  change = state.old_id ? changes.fetch(transition.symbol, :same) : :added
                  edges << [from, "n#{transition.to}", transition.symbol, change]
                end
              end
              if state.old_id
                @old_nodes.fetch(state.old_id).transitions.each do |transition|
                  next if state.new_id && ![:removed, :retargeted].include?(changes[transition.symbol])

                  edges << [from, @old_ids.fetch(transition.to), transition.symbol, :removed]
                end
              end
            end
            edges
          end

          # @rbs (Array[edge] edges) -> Set[String]
          def visible_nodes(edges)
            return @states.map { |state| node_id(state) }.to_set if @context == -1

            neighbors = Hash.new { |h, id| h[id] = [] } #: Hash[String, Array[String]]
            edges.each do |from, to, _, _|
              neighbors[from] << to
              neighbors[to] << from
            end
            frontier = @states.map { |state| node_id(state) unless state.status == :unchanged }.compact
            visible = frontier.to_set
            @context.times do
              frontier = frontier.flat_map { |id| neighbors.fetch(id, []) }.select { |id| visible.add?(id) }
              break if frontier.empty?
            end
            visible
          end

          # @rbs (String text) -> String
          def escape(text)
            text.gsub(/["\\]/) { |char| "\\#{char}" }.gsub("\n", "\\n")
          end

          # @rbs (Symbol kind) -> String
          def style(kind)
            case kind
            when :added, :split then ', color="green"'
            when :removed, :merged then ', color="red", style="dashed"'
            when :changed, :retargeted, :selection_changed, :kind_changed then ', color="orange"'
            when :unchanged then ', color="gray"'
            else ""
            end
          end
        end
      end
    end
  end
end
