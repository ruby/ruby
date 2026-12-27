# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Grammar
    class Inline
      class Action
        # Keep a whole YYSTYPE copy together when a later expansion replaces its source.
        class GeneratedCode < Lexer::Token::UserCode
          # Stack references start with "(".
          STACK_REFERENCE_START = /[$@\/"'(]/ #: Regexp

          private

          # @rbs () -> Regexp
          def reference_start
            STACK_REFERENCE_START
          end

          # @rbs (StringScanner scanner) -> Reference?
          def scan_reference(scanner)
            if (text = scanner.scan(/\(yyvsp\[1 \+ \$:([0-9]+)\]\)/))
              index = scanner[1].to_i
              Reference.new(type: :stack_value, index: index, first_column: scanner.charpos - text.length, last_column: scanner.charpos)
            else
              super
            end
          end
        end
      end
    end
  end
end
