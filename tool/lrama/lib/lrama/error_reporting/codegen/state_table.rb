# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Codegen
      # A row only specifies transitions for LR states reachable at that depth
      # in a parser stack. Two rows can share storage if those transitions agree.
      class StateTable
        # @rbs!
        #   type edge = [Integer, Integer]
        #   type row = Hash[Integer, edge]

        attr_reader :rows #: Array[row]
        attr_reader :logical_rows, :alphabet, :entries #: Array[Integer]

        # A destination is relative to its pattern. Small patterns can share
        # the same row even when they continue with different diagnostics.
        # @rbs (Array[Array[row]] patterns, Integer state_count) -> void
        def initialize(patterns, state_count)
          logical = [] #: Array[row]
          @entries = patterns.map do |rows|
            entry = logical.size
            states, merged = minimize(rows)
            # The entry (original row zero) is always in the first group.
            raise "invalid DFA entry" unless states.fetch(0).zero?
            logical.concat(merged)
            entry
          end
          @logical_rows, physical = partition(logical, [logical.each_index.to_a])
          columns = Array.new(state_count) { {} } #: Array[row]
          physical.each_with_index do |row, id|
            row.each { |state, edge| columns.fetch(state)[id] = edge }
          end
          @alphabet, symbols = partition(columns, [columns.each_index.to_a])
          @rows = Array.new(physical.size) { {} }
          symbols.each_with_index do |column, id|
            column.each { |row, edge| @rows.fetch(row)[id] = edge }
          end
        end

        # @rbs (Array[row] rows) -> [Array[Integer], Array[row]]
        def minimize(rows)
          classes = Array.new(rows.size, 0)
          groups = [rows.each_index.to_a]
          loop do
            destinations = {} #: Hash[edge, edge]
            mapped = rows.map do |row|
              row.transform_values do |edge|
                destinations[edge] ||= begin
                  dest, action = edge
                  [dest < 0 ? dest : classes.fetch(dest), action]
                end
              end
            end
            ids, merged = partition(mapped, groups)
            return [ids, merged] if ids == classes
            classes = ids
            groups = ids.each_index.group_by { |i| ids.fetch(i) }.values
          end
        end

        private

        # @rbs (Array[row] rows, Array[Array[Integer]] groups) -> [Array[Integer], Array[row]]
        def partition(rows, groups)
          ids = Array.new(rows.size, 0)
          merged = [] #: Array[row]
          groups.each do |group|
            first = merged.size
            group.sort_by { |i| [-rows.fetch(i).size, i] }.each do |i|
              row = rows.fetch(i)
              id = (first...merged.size).find do |n|
                other = merged.fetch(n)
                row.all? { |key, value| !other.key?(key) || other[key] == value }
              end
              if id
                merged.fetch(id).merge!(row)
                ids[i] = id
              else
                ids[i] = merged.size
                merged << row.dup
              end
            end
          end
          [ids, merged]
        end
      end
    end
  end
end
