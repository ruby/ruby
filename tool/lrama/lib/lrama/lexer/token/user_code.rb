# rbs_inline: enabled
# frozen_string_literal: true

require "strscan"

module Lrama
  class Lexer
    module Token
      class UserCode < Base
        attr_accessor :tag #: Lexer::Token::Tag?

        # @rbs () -> Array[Lrama::Grammar::Reference]
        def references
          @references ||= _references
        end

        # @rbs () -> bool
        def empty?
          references
          !!@empty
        end

        # Returning nil preserves the reference as it was written.
        # @rbs () { (Lrama::Grammar::Reference) -> String? } -> String
        def replace_references
          code = s_value.dup
          references.reverse_each do |ref|
            if (replacement = yield ref)
              code[ref.first_column...ref.last_column] = replacement
            end
          end
          code
        end

        private

        # References, comments and literals begin with these characters.
        REFERENCE_START = /[$@\/"']/ #: Regexp

        # Characters which need a look by #_references. Subclasses recognizing more
        # references need to extend this.
        #
        # @rbs () -> Regexp
        def reference_start
          REFERENCE_START
        end

        # @rbs () -> Array[Lrama::Grammar::Reference]
        def _references
          code = s_value
          scanner = StringScanner.new(code)
          start_pattern = reference_start
          references = [] #: Array[Grammar::Reference]

          # Whether the code has anything other than whitespace, comments and references.
          has_code = false
          while true
            unless has_code
              scanner.skip(/\s+/)
              break if scanner.eos?
              has_code = true unless scanner.match?(start_pattern)
            end

            break unless scanner.skip_until(start_pattern)

            scanner.pos -= 1
            case code.getbyte(scanner.pos)
            when 47 # /
              if scanner.skip(/\/\*/)
                scanner.skip_until(/\*\//) || scanner.terminate
              elsif !scanner.skip(%r{//(?:\\\r?\n|[^\n])*})
                scanner.pos += 1
                has_code = true
              end
            when 34 # "
              scanner.pos += 1
              scanner.skip(/(?:\\.|[^"\\])*+"?/m)
              has_code = true
            when 39 # '
              scanner.pos += 1
              scanner.skip(/(?:\\.|[^'\\])*+'?/m)
              has_code = true
            else
              if (reference = scan_reference(scanner))
                references << reference
              else
                scanner.pos += 1
                has_code = true
              end
            end
          end

          @empty = !has_code && references.empty?
          references
        end

        # @rbs (StringScanner scanner) -> Lrama::Grammar::Reference?
        def scan_reference(scanner)
          if reference = scanner.scan(/
            # $ references
            # It need to wrap an identifier with brackets to use ".-" for identifiers
            \$(#{Lrama::Lexer::TAG_PATTERN})?(?:
              (\$)                            # $$, $<long>$
            | (-?\d+)                         # $1, $0, $-1, $<long>-1
            | ([a-zA-Z_][a-zA-Z0-9_]*)        # $foo, $expr, $<long>program (named reference without brackets)
            | \[([a-zA-Z_.][-a-zA-Z0-9_.]*)\] # $[expr.right], $[expr-right], $<long>[expr.right] (named reference with brackets)
            )
          |
            # @ references
            # It need to wrap an identifier with brackets to use ".-" for identifiers
            @(?:
              (\$)                            # @$
            | (\d+)                           # @1
            | ([a-zA-Z_][a-zA-Z0-9_]*)        # @foo, @expr (named reference without brackets)
            | \[([a-zA-Z_.][-a-zA-Z0-9_.]*)\] # @[expr.right], @[expr-right]  (named reference with brackets)
            )
          |
            # $: references
            \$:
            (?:
              (\$)                            # $:$
            | (\d+)                           # $:1
            | ([a-zA-Z_][a-zA-Z0-9_]*)        # $:foo, $:expr (named reference without brackets)
            | \[([a-zA-Z_.][-a-zA-Z0-9_.]*)\] # $:[expr.right], $:[expr-right] (named reference with brackets)
            )
          /xo)
            last_column = scanner.charpos
            start = last_column - reference.length
            case
            # $ references
            when scanner[2] # $$, $<long>$
              tag = scanner[1] ? Lrama::Lexer::Token::Tag.new(s_value: scanner[1]) : nil
              return Lrama::Grammar::Reference.new(type: :dollar, name: "$", ex_tag: tag, first_column: start, last_column: last_column)
            when scanner[3] # $1, $0, $-1, $<long>-1
              tag = scanner[1] ? Lrama::Lexer::Token::Tag.new(s_value: scanner[1]) : nil
              number = Integer(scanner[3], 10)
              return Lrama::Grammar::Reference.new(type: :dollar, number: number, index: number, ex_tag: tag, first_column: start, last_column: last_column)
            when scanner[4] # $foo, $expr, $<long>program (named reference without brackets)
              tag = scanner[1] ? Lrama::Lexer::Token::Tag.new(s_value: scanner[1]) : nil
              return Lrama::Grammar::Reference.new(type: :dollar, name: scanner[4], ex_tag: tag, first_column: start, last_column: last_column)
            when scanner[5] # $[expr.right], $[expr-right], $<long>[expr.right] (named reference with brackets)
              tag = scanner[1] ? Lrama::Lexer::Token::Tag.new(s_value: scanner[1]) : nil
              return Lrama::Grammar::Reference.new(type: :dollar, name: scanner[5], ex_tag: tag, first_column: start, last_column: last_column)

            # @ references
            when scanner[6] # @$
              return Lrama::Grammar::Reference.new(type: :at, name: "$", first_column: start, last_column: last_column)
            when scanner[7] # @1
              return Lrama::Grammar::Reference.new(type: :at, number: Integer(scanner[7]), index: Integer(scanner[7]), first_column: start, last_column: last_column)
            when scanner[8] # @foo, @expr (named reference without brackets)
              return Lrama::Grammar::Reference.new(type: :at, name: scanner[8], first_column: start, last_column: last_column)
            when scanner[9] # @[expr.right], @[expr-right]  (named reference with brackets)
              return Lrama::Grammar::Reference.new(type: :at, name: scanner[9], first_column: start, last_column: last_column)

            # $: references
            when scanner[10] # $:$
              return Lrama::Grammar::Reference.new(type: :index, name: "$", first_column: start, last_column: last_column)
            when scanner[11] # $:1
              return Lrama::Grammar::Reference.new(type: :index, number: Integer(scanner[11]), index: Integer(scanner[11]), first_column: start, last_column: last_column)
            when scanner[12] # $:foo, $:expr (named reference without brackets)
              return Lrama::Grammar::Reference.new(type: :index, name: scanner[12], first_column: start, last_column: last_column)
            when scanner[13] # $:[expr.right], $:[expr-right] (named reference with brackets)
              return Lrama::Grammar::Reference.new(type: :index, name: scanner[13], first_column: start, last_column: last_column)
            end
          end
        end
      end
    end
  end
end
