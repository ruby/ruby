# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      module Formatter
        class Text
          # @rbs (Result result, Graph old_graph, Graph new_graph, color: bool) -> void
          def initialize(result, old_graph, new_graph, color:)
            @result = result
            @old_nodes = old_graph.states_by_id
            @new_nodes = new_graph.states_by_id
            @color = color
          end

          # @rbs () -> String
          def render
            summary = @result.summary
            lines = [
              "--- #{@result.old_meta.grammar_file} (#{@result.old_meta.lr_type}, #{summary.old_states} states)",
              "+++ #{@result.new_meta.grammar_file} (#{@result.new_meta.lr_type}, #{summary.new_states} states)",
              "",
              "Summary",
              "  states      #{summary.old_states} -> #{summary.new_states}   #{counts(summary.by_status, %i[unchanged changed added removed split merged])}",
              "  matched     #{counts(summary.by_match_kind, %i[initial kernel isocore path similar])}",
              "  conflicts   S/R #{summary.old_conflicts[:shift_reduce]} -> #{summary.new_conflicts[:shift_reduce]}, R/R #{summary.old_conflicts[:reduce_reduce]} -> #{summary.new_conflicts[:reduce_reduce]}",
            ]
            { rules: @result.rules, symbols: @result.symbols }.each do |name, delta|
              lines << "  #{name.to_s.ljust(11)} +#{delta.fetch(:added).size} -#{delta.fetch(:removed).size}"
              lines.concat(set_lines(name, delta))
            end
            @result.states.each do |state|
              next if state.status == :unchanged

              heading = "State #{state.old_id || '-'} -> #{state.new_id || '-'}  [#{state.status}]"
              heading += "  matched by #{state.match_kind}" if state.match_kind
              lines << "" << paint(state.status, heading)
              if state.status == :changed
                state.changes.each do |name, delta|
                  lines << "  #{name.to_s.tr('_', ' ')}"
                  lines.concat(change_lines(name, delta))
                end
              else
                node = state.new_id ? @new_nodes.fetch(state.new_id) : @old_nodes.fetch(state.old_id)
                lines << "  kernel"
                node.kernel.each { |item| lines << "    #{item}" }
                unless node.transitions.empty?
                  lines << "  transitions"
                  node.transitions.each { |t| lines << "    #{t.symbol} -> #{t.to}" }
                end
                unless node.conflicts.empty?
                  lines << "  conflicts"
                  kind = state.new_id ? :added : :removed
                  lines.concat(set_lines(:conflicts, { kind => node.conflict_entries }))
                end
              end
            end
            lines.join("\n") + "\n"
          end

          private

          # @rbs (Hash[Symbol, Integer] values, Array[Symbol] order) -> String
          def counts(values, order)
            order.map { |key| "#{key} #{values[key]}" if values.fetch(key, 0) > 0 }.compact.join(", ")
          end

          # @rbs (Symbol name, untyped delta) -> Array[String]
          def change_lines(name, delta)
            case name
            when :kernel, :conflicts, :resolutions
              set_lines(name, delta)
            when :transitions
              delta.map do |entry|
                target = case entry[:change]
                         when :added then "-> #{entry[:new_to]}"
                         when :removed then "-> #{entry[:old_to]}"
                         when :retargeted then "#{entry[:old_to]} -> #{entry[:new_to]}"
                         else "-> #{entry.fetch(:new_to)}"
                         end
                details = ["#{entry[:symbol]}  #{target}"]
                if entry.key?(:old_selected) && entry.key?(:new_selected) && entry[:old_selected] != entry[:new_selected]
                  details << "selected #{entry[:old_selected]} -> #{entry[:new_selected]}"
                end
                if entry.key?(:old_kind) && entry.key?(:new_kind) && entry[:old_kind] != entry[:new_kind]
                  details << "#{entry[:old_kind]} -> #{entry[:new_kind]}"
                end
                line(entry[:change], details.join("  "))
              end
            when :reductions
              delta.map do |entry|
                parts = [entry.fetch(:rule)]
                %i[lookahead selected].each do |key|
                  next unless (diff = entry[key])

                  tokens = diff.fetch(:added).map { |s| "+#{s}" } + diff.fetch(:removed).map { |s| "-#{s}" }
                  parts << "#{key} #{tokens.join(' ')}"
                end
                line(entry.fetch(:change), parts.join("  "))
              end
            else
              [line(:changed, "#{delta[:old] || '-'} -> #{delta[:new] || '-'}")]
            end
          end

          # @rbs (Symbol name, Hash[Symbol, untyped] delta) -> Array[String]
          def set_lines(name, delta)
            delta.flat_map do |kind, items|
              items.map do |item|
                text = case name
                       when :conflicts
                         "#{item[:type]} on #{item[:symbol]} (#{item[:rules].join(', ')})"
                       when :resolutions
                         reason = if item[:which] == :error
                                    "%nonassoc"
                                  elsif item[:by_precedence]
                                    item[:which] == :shift ? "%right" : "%left"
                                  else
                                    "precedence"
                                  end
                         "#{item[:symbol]}  #{item[:rule]} -> #{item[:which]} (#{reason})"
                       else
                         item
                       end
                line(kind, text)
              end
            end
          end

          # @rbs (Symbol kind, String text) -> String
          def line(kind, text)
            mark = { added: "+", removed: "-" }.fetch(kind, "~")
            "    " + paint(kind, "#{mark} #{text}")
          end

          # @rbs (Symbol kind, String text) -> String
          def paint(kind, text)
            return text unless @color

            code = case kind
                   when :added, :split then 32
                   when :removed, :merged then 31
                   else 33
                   end
            "\e[#{code}m#{text}\e[0m"
          end
        end
      end
    end
  end
end
