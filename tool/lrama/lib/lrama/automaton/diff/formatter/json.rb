# rbs_inline: enabled
# frozen_string_literal: true

require "json"

module Lrama
  module Automaton
    module Diff
      module Formatter
        class Json
          # @rbs (Result result, Graph old_graph, Graph new_graph) -> void
          def initialize(result, old_graph, new_graph)
            @result = result
            @old_nodes = old_graph.states_by_id
            @new_nodes = new_graph.states_by_id
          end

          # @rbs () -> String
          def render
            summary = @result.summary
            document = {
              format: "lrama-graph-diff",
              format_version: 1,
              old: { meta: @result.old_meta.to_h, states_count: summary.old_states },
              new: { meta: @result.new_meta.to_h, states_count: summary.new_states },
              summary: summary.to_h,
              rules: @result.rules,
              symbols: @result.symbols,
              states: @result.states.map { |state| state_record(state) },
            }
            JSON.pretty_generate(document) + "\n"
          end

          private

          # @rbs (StateDiff state) -> Hash[Symbol, untyped]
          def state_record(state)
            record = state.to_h
            if state.new_id && !state.old_id
              record[:new_node] = Snapshot.to_h(@new_nodes.fetch(state.new_id))
            elsif state.old_id && !state.new_id
              record[:old_node] = Snapshot.to_h(@old_nodes.fetch(state.old_id))
            end
            record
          end
        end
      end
    end
  end
end
