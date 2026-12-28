# rbs_inline: enabled
# frozen_string_literal: true

require "strscan"

require_relative "../../lexer"
require_relative "error"
require_relative "lexer/token"

module Lrama
  module ErrorReporting
    module Syntax
      class Lexer
        IDENT = /[a-zA-Z_][a-zA-Z0-9_]*/
        QUOTED = /"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'/m
        COMMENT = %r{/\*.*?\*/|//(?:\\(?:\r?\n|.)|[^\\\n])*}m
        RAW_STRING = /(?:u8|[uUL])?R"(?<delimiter>[^()\\\x00-\x20\x7f]{0,16})\(.*?\)\k<delimiter>"/m
        PP_NUMBER = /\.?[0-9](?:[eEpP][+-]|[a-zA-Z0-9_.]|'[a-zA-Z0-9_])*/
        C_TOKEN = Regexp.union(RAW_STRING, QUOTED, COMMENT, PP_NUMBER, IDENT)
        CAPTURE = /(?<kind>[$@])(?:<(?<tag>[a-zA-Z_]\w*(?:(?:\.|->)[a-zA-Z_]\w*)*)>)?(?<name>#{IDENT})/
        KEYWORDS = { "rule" => :RULE, "error" => :ERROR, "parse" => :PARSE, "_" => "_" }.freeze #: Hash[String, Symbol | String]

        # @rbs (String code) { (:value | :location, String, String?) -> String } -> String
        def self.rewrite_references(code)
          code.gsub(Regexp.union(C_TOKEN, CAPTURE)) do |text|
            if (name = Regexp.last_match(:name))
              yield(Regexp.last_match(:kind) == "$" ? :value : :location, name, Regexp.last_match(:tag))
            else
              text
            end
          end
        end

        attr_reader :path #: String

        # @rbs (String source, String path) -> void
        def initialize(source, path)
          @scan = StringScanner.new(source)
          @path = path
          @line_starts = [0] #: Array[Integer]
          source.each_line { |line| @line_starts << @line_starts.last + line.bytesize if line.end_with?("\n") }
          @previous = nil #: (String | Symbol)?
          @after_rule_name = false
        end

        # @rbs () -> ([String | Symbol, Token] | [false, nil])
        def next_token
          loop do
            next if @scan.skip(/\s+/) || @scan.skip(COMMENT)
            break
          end

          at = @scan.pos
          return [false, nil] if @scan.eos?

          if @scan.scan(/%\{/)
            type, text = :SECTION, read_c(nil, "%}", at)
          elsif @scan.scan(/\{/)
            type, text = :ACTION, read_c("{", "}", at)
          elsif @after_rule_name && @scan.scan(/\(/)
            type, text = :PARAMS, read_c("(", ")", at)
          elsif (text = @scan.scan(/%partial\b/))
            type = :PARTIAL
          elsif (text = @scan.scan(Lrama::Lexer::IDENTIFIER_PATTERN))
            type = identifier_type(text)
          elsif (text = @scan.scan(QUOTED))
            type = :LITERAL
          elsif (text = @scan.scan(%r{[|;@(),.:*=/?\[\]]}))
            fail_at(at, "unterminated comment") if text == "/" && @scan.peek(1) == "*"
            type = text
          else
            message = @scan.check(/['"]/) ? "unterminated quoted symbol" : "unexpected character #{@scan.peek(1).inspect}"
            fail_at(at, message)
          end

          @after_rule_name = @previous == :RULE && [:NAME, :RULE, :PARSE, :ERROR].include?(type)
          @previous = type
          line, column = location(at)
          [type, Token.new(text, line, column)]
        end

        # @rbs (?Integer pos) -> [Integer, Integer]
        def location(pos = @scan.pos)
          line = @line_starts.bsearch_index { |start| start > pos } || @line_starts.size
          [line, pos - @line_starts[line - 1] + 1]
        end

        private

        # @rbs (String text) -> (String | Symbol)
        def identifier_type(text)
          return "." if text == "."
          return :SYMBOL unless /\A#{IDENT}\z/.match?(text)

          KEYWORDS.fetch(text, :NAME)
        end

        # @rbs (Integer pos, String message) -> bot
        def fail_at(pos, message)
          line, column = location(pos)
          raise Error, "#{@path}:#{line}:#{column}: #{message}"
        end

        # @rbs (String? opening, String closing, Integer at) -> String
        def read_c(opening, closing, at)
          start = @scan.pos
          depth = 1
          until @scan.eos?
            next if @scan.skip(C_TOKEN)
            fail_at(@scan.pos, "unterminated C literal or comment") if @scan.check(%r{["']|/\*})
            if @scan.peek(closing.bytesize) == closing
              finish = @scan.pos
              @scan.pos += closing.bytesize
              depth -= 1
              return @scan.string.byteslice(start...finish) if depth.zero?
            elsif opening && @scan.peek(1) == opening
              depth += 1
              @scan.pos += 1
            else
              @scan.getch
            end
          end
          fail_at(at, "unterminated C fragment, expected #{closing}")
        end
      end
    end
  end
end
