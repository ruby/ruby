# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Lexer
    module Token
      class Char < Base
        # @rbs (String literal) -> Integer?
        def self.codepoint(literal)
          case literal[1..-2]
          when "\\a"
            7
          when "\\b"
            8
          when "\\f"
            12
          when "\\n"
            10
          when "\\r"
            13
          when "\\t"
            9
          when "\\v"
            11
          when "\\\""
            34
          when "\\'"
            39
          when "\\?"
            63
          when "\\\\"
            92
          when /\A\\([0-7]{1,3})\z/
            Integer($1, 8)
          when /\A\\[xuU]([0-9a-fA-F]+)\z/
            Integer($1, 16)
          when /\A(.)\z/
            $1&.bytes&.first
          end
        end

        # @rbs () -> void
        def validate
          validate_ascii_code_range
        end

        private

        # @rbs () -> void
        def validate_ascii_code_range
          unless s_value.ascii_only?
            errors << "Invalid character: `#{s_value}`. Only ASCII characters are allowed."
          end
        end
      end
    end
  end
end
