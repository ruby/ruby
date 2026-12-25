# rbs_inline: enabled
# frozen_string_literal: true

require_relative "state_table"
require_relative "capture_registers"
require_relative "row_packer"

module Lrama
  module ErrorReporting
    module Codegen
      class Tables
        # @rbs (Array[Machine::Pattern] patterns, GrammarView view, Array[Hash[Integer, Integer]]? shifted_lengths) -> void
        def initialize(patterns, view, shifted_lengths)
          @shifted_state_only = !shifted_lengths.nil?
          @data = [] #: Array[Integer]
          @offsets = {} #: Hash[Array[Integer], Integer]
          patterns_rows = [] #: Array[Array[StateTable::row]]
          @patterns = patterns.map.with_index do |pattern, index|
            dfa = pattern.dfa
            rows = [] #: Array[StateTable::row]
            patterns_rows << rows
            count = pattern.captures.size
            if shifted_lengths
              rows << shifted_lengths.fetch(index).transform_values { |length| [-1, length] }
              slots = 0
            else
              outgoing = dfa.rows.map { |row| row.values.uniq }
              registers = CaptureRegisters.new(count, dfa.transitions, outgoing, dfa.register_count)
              dfa.rows.each_with_index do |row, i|
                edges = {} #: Hash[Integer, StateTable::edge]
                rows << row.transform_values do |id|
                  edges[id] ||= begin
                    dest, _, accept = dfa.transitions.fetch(id)
                    offset = record(registers.program(i, id))
                    [dest, 2 * offset + (accept ? 1 : 0)]
                  end
                end
              end
              slots = registers.slots
            end
            allowed = pattern.lookahead
            [count, slots, allowed ? record(allowed) : 0, allowed ? allowed.size + 1 : 0]
          end
          table = StateTable.new(patterns_rows, view.state_count)
          @entries = table.entries
          @logical_rows = table.logical_rows
          @alphabet = table.alphabet
          @packer = RowPacker.new((@alphabet.max || 0) + 1)
          @destinations, @actions = [], []
          edge_ids = {} #: Hash[StateTable::edge, Integer]
          table.rows.each do |row|
            @packer.append(row.transform_values { |edge| intern_edge(edge, edge_ids) })
          end
        end

        # @rbs () -> String
        def render
          tables = {"data" => @data, "patterns" => @patterns.flatten, "entries" => @entries,
                    "rows" => @logical_rows, "alphabet" => @alphabet, "offsets" => @packer.offsets,
                    "bytes" => @packer.data, "palette" => @packer.palette,
                    "destinations" => @destinations, "actions" => @actions}
          tables.delete("destinations") if @shifted_state_only
          declarations = tables.map do |name, numbers|
            numbers = [0] if numbers.empty?
            type = case numbers.max
                   when 0..255 then "yytype_uint8"
                   when 256..65535 then "yytype_uint16"
                   else "int"
                   end
            rows = numbers.each_slice(14).map { |xs| "  " + xs.join(", ") }.join(",\n")
            "static const #{type} yysyntaxdiag_#{name}[] = {\n#{rows}\n};\n"
          end
          runtime = File.read(File.expand_path("../../../../template/bison/_syntax_diagnostic.c", File.dirname(__FILE__)))
          sizes = <<~C
            #define YYSYNTAXDIAG_KEY_BYTES #{@packer.key_bytes}
            #define YYSYNTAXDIAG_MASK_BYTES #{@packer.mask_bytes}
            #define YYSYNTAXDIAG_SHIFTED_STATE_ONLY #{@shifted_state_only ? 1 : 0}
          C
          sizes + declarations.join("\n") + "\n" + runtime
        end

        private

        # @rbs (StateTable::edge edge, Hash[StateTable::edge, Integer] ids) -> Integer
        def intern_edge(edge, ids)
          ids[edge] ||= begin
            dest, action = edge
            @destinations << dest + 2
            @actions << action
            @actions.size - 1
          end
        end

        # @rbs (Array[Integer] values) -> Integer
        def record(values)
          @offsets[values] ||= begin
            start = @data.size
            @data.concat(values)
            start
          end
        end
      end
    end
  end
end
