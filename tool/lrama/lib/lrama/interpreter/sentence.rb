# rbs_inline: enabled
# frozen_string_literal: true

require "strscan"

module Lrama
  class Interpreter
    class Sentence
      # @rbs (Grammar grammar) -> void
      def initialize(grammar)
        @numbers = {} #: Hash[String, Integer]
        grammar.terms.each do |symbol|
          @numbers[symbol.name] = symbol.number
          @numbers[symbol.alias_name] = symbol.number if symbol.alias_name
        end
        @eof = grammar.eof_symbol.number
        @numbers["YYEOF"] = @eof
        @start = grammar.rules.fetch(0).rhs.fetch(0).name
      end

      # @rbs (Array[String] | String input) -> Array[Integer]
      def token_numbers(input)
        tokens = input.is_a?(String) ? scan(input) : input
        return [] if tokens == ["%empty"]
        tokens.map.with_index do |name, index|
          number = @numbers.fetch(name) { raise ArgumentError, unknown_token(name) }
          raise ArgumentError, "tokens after YYEOF" if number == @eof && index + 1 < tokens.length
          number
        end
      end

      private

      # @rbs (String input) -> Array[String]
      def scan(input)
        scanner = StringScanner.new(input.lstrip)
        if scanner.scan(/([^\s:'"]+):/)
          name = scanner[1]
          raise ArgumentError, "unknown start symbol #{name.inspect}; expected #{@start.inspect}" unless name == @start
          scanner.skip(/\s+/)
        end

        tokens = [] #: Array[String]
        until scanner.eos?
          name = scanner.scan(/"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|[^\s'"]+/)
          raise ArgumentError, "invalid token spelling near #{scanner.rest.inspect}" unless name
          tokens << name
          break if scanner.eos?
          raise ArgumentError, "expected whitespace before #{scanner.rest.inspect}" unless scanner.skip(/\s+/)
        end
        tokens
      end

      # @rbs (String name) -> String
      def unknown_token(name)
        candidates = @numbers.keys.map do |spelling|
          next if (spelling.length - name.length).abs > 2
          distance = edit_distance(name, spelling)
          [distance, spelling] if distance <= 2
        end
        candidate = candidates.compact.min
        hint = candidate ? "; did you mean #{candidate.last.inspect}?" : ""
        "unknown token #{name.inspect}#{hint}"
      end

      # @rbs (String name, String spelling) -> Integer
      def edit_distance(name, spelling)
        row = (0..spelling.length).to_a
        letters = spelling.chars
        name.each_char.with_index do |letter, index|
          next_row = [index + 1]
          letters.each_with_index do |other, column|
            next_row << [
              next_row.fetch(column) + 1,
              row.fetch(column + 1) + 1,
              row.fetch(column) + (letter == other ? 0 : 1)
            ].min
          end
          row = next_row
        end
        row.fetch(-1)
      end
    end
  end
end
