# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Codegen
      # Each row stores a default edge and a small palette of exceptions.
      # Sparse rows list keys. Dense rows use a membership bitmap and the
      # number of preceding set bits indexes the same packed palette slots.
      class RowPacker
        attr_reader :key_bytes, :mask_bytes #: Integer
        attr_reader :offsets, :data, :palette #: Array[Integer]

        # @rbs (Integer classes) -> void
        def initialize(classes)
          @key_bytes = ((classes - 1).bit_length + 7) / 8
          @mask_bytes = (classes + 7) / 8
          @offsets, @data, @palette = [], [], []
        end

        # @rbs (Hash[Integer, Integer] row) -> void
        def append(row)
          counts = Hash.new(0) #: Hash[Integer, Integer]
          row.each_value { |edge| counts[edge] += 1 }
          default = counts.max_by { |_, n| n }&.first || 0
          keys = row.keys.select { |key| row.fetch(key) != default }.sort
          edges = keys.map { |key| row.fetch(key) }.uniq
          slots = edges.each_with_index.to_h
          width = edges.empty? ? 0 : (edges.size - 1).bit_length

          @offsets << @data.size
          unsigned(@palette.size)
          @palette.concat([default] + edges)
          @data << width
          if keys.size * @key_bytes <= @mask_bytes
            unsigned(keys.size + 1)
            keys.each { |key| @key_bytes.times { |i| @data << ((key >> (8 * i)) & 255) } }
          else
            unsigned(0)
            mask = Array.new(@mask_bytes, 0)
            keys.each { |key| mask[key / 8] |= 1 << (key % 8) }
            @data.concat(mask)
          end
          buffer = bits = 0
          keys.each do |key|
            buffer |= slots.fetch(row.fetch(key)) << bits
            bits += width
            while bits >= 8
              @data << (buffer & 255)
              buffer >>= 8
              bits -= 8
            end
          end
          @data << buffer if bits > 0
        end

        private

        # @rbs (Integer value) -> void
        def unsigned(value)
          while value >= 128
            @data << (128 | (value & 127))
            value >>= 7
          end
          @data << value
        end
      end
    end
  end
end
