# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module RandomSentence
    # Spells terminals with a token map, string aliases, or character literals.
    class Concretizer
      # @rbs (Hash[String, untyped] token_map, random: Random) -> void
      def initialize(token_map, random:)
        token_map.each do |name, value|
          next if value.is_a?(String) || (value.is_a?(Array) && !value.empty? && value.all?(String))
          raise ArgumentError, "token map value for #{name} must be a string or a non-empty array of strings"
        end
        @token_map = token_map #: Hash[String, String | Array[String]]
        @random = random
      end

      # @rbs (Array[Grammar::Symbol] symbols) -> Array[Grammar::Symbol]
      def unspellable(symbols)
        symbols.reject { |symbol| @token_map.key?(symbol.name) || fixed_spelling(symbol) }
      end

      # @rbs (Array[Grammar::Symbol] symbols) -> String
      def concretize(symbols)
        text = +""
        symbols.each do |symbol|
          text << " " unless text.empty? || text.end_with?("\n")
          text << spelling(symbol)
        end
        text
      end

      private

      # @rbs (Grammar::Symbol symbol) -> String
      def spelling(symbol)
        case (value = @token_map[symbol.name])
        when String then value
        when Array then value.sample(random: @random) || raise
        else fixed_spelling(symbol) || raise(ArgumentError, "no spelling for #{symbol.name}")
        end
      end

      # @rbs (Grammar::Symbol symbol) -> String?
      def fixed_spelling(symbol)
        alias_name = symbol.alias_name
        return alias_name[1...-1]&.gsub(/\\(["\\])/, '\1') if alias_name&.start_with?('"')
        [symbol.token_id].pack("U") if symbol.character?
      end
    end
  end
end
