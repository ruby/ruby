# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class GrammarPrinter
    class Names
      PUNCTUATION_NAMES = {
        "," => "COMMA", ";" => "SEMICOLON", ":" => "COLON", "." => "DOT",
        "+" => "PLUS", "-" => "MINUS", "*" => "STAR", "/" => "SLASH",
        "(" => "LPAREN", ")" => "RPAREN", "[" => "LBRACKET", "]" => "RBRACKET",
        "{" => "LBRACE", "}" => "RBRACE", "=" => "EQUAL", "|" => "PIPE"
      }.transform_keys(&:ord).freeze #: Hash[Integer, String]
      IDENTIFIER = /\A#{Lexer::IDENTIFIER_PATTERN}\z/.freeze #: Regexp
      QUOTED_LITERAL = /'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"/.freeze #: Regexp
      attr_reader :origins #: Hash[String, [String, String]]

      # @rbs (Grammar grammar, Set[Grammar::Symbol] shared) -> void
      def initialize(grammar, shared)
        @used = grammar.symbols.map(&:name).to_set
        @names = {} #: Hash[String, String]
        @origins = {} #: Hash[String, [String, String]]
        grammar.parameterized_resolver.instantiations.each do |name, invocation|
          if IDENTIFIER.match?(name)
            @origins[name] = [name, invocation.expression]
          else
            output_name = reserve_name(mangle(name))
            @names[name] = output_name
            @origins[output_name] = [name, invocation.expression]
          end
        end
        return if shared.empty?

        keys = Automaton::Normalizer.new(grammar)
        shared.each do |symbol|
          name = reserve_name("lrama_midrule_#{symbol.name.delete('^0-9')}")
          @names[symbol.name] = name
          @origins[name] = [keys.symbol_key(symbol), "shared midrule action"]
        end
      end

      # @rbs (String name) -> String
      def output(name)
        @names.fetch(name, name)
      end

      private

      # @rbs (String name) -> String
      def mangle(name)
        name.gsub(QUOTED_LITERAL) do |literal|
          body = literal[1...-1] || ""
          if literal.start_with?("'")
            if (codepoint = Lexer::Token::Char.codepoint(literal))
              PUNCTUATION_NAMES.fetch(codepoint) { format("x%02x", codepoint) }
            else
              "x#{body.unpack1('H*')}"
            end
          else
            "str_#{body.gsub(/[^a-zA-Z0-9]/, '_')}"
          end
        end
      end

      # @rbs (String base) -> String
      def reserve_name(base)
        candidate = base
        suffix = 2
        while @used.include?(candidate)
          candidate = "#{base}_#{suffix}"
          suffix += 1
        end
        @used.add(candidate)
        candidate
      end
    end
  end
end
