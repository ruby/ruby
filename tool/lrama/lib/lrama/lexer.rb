# rbs_inline: enabled
# frozen_string_literal: true

require "strscan"

require_relative "lexer/grammar_file"
require_relative "lexer/location"
require_relative "lexer/token"

module Lrama
  class Lexer
    # @rbs!
    #
    #   type token = lexer_token | c_token
    #
    #   type lexer_token = [String, Token::Token]  |
    #                      [::Symbol, Token::Tag]  |
    #                      [::Symbol, Token::Char] |
    #                      [::Symbol, Token::Str]  |
    #                      [::Symbol, Token::Int]  |
    #                      [::Symbol, Token::Ident]
    #
    #   type c_token = [:C_DECLARATION, Token::UserCode]

    attr_reader :head_line #: Integer
    attr_reader :head_column #: Integer
    attr_reader :line #: Integer
    attr_accessor :status #: :initial | :c_declaration
    attr_accessor :end_symbol #: String?

    SYMBOLS = ['%{', '%}', '%%', '{', '}', '\[', '\]', '\(', '\)', '\,', ':', '\|', ';'].freeze #: Array[String]
    PERCENT_TOKENS = %w(
      %union
      %token
      %type
      %nterm
      %left
      %right
      %nonassoc
      %expect
      %define
      %require
      %printer
      %destructor
      %param
      %lex-param
      %parse-param
      %initial-action
      %precedence
      %prec
      %error-token
      %before-reduce
      %after-reduce
      %after-shift-error-token
      %after-shift
      %after-pop-stack
      %empty
      %code
      %rule
      %no-stdlib
      %inline
      %locations
      %categories
      %start
    ).freeze #: Array[String]
    IDENTIFIER_PATTERN = /[a-zA-Z_.][-a-zA-Z0-9_.]*/.freeze #: Regexp
    SYMBOL_PATTERN = Regexp.new(SYMBOLS.join('|')) #: Regexp
    PERCENT_TOKEN_PATTERN = Regexp.new("(?:#{PERCENT_TOKENS.join('|')})(?![-a-zA-Z0-9_.])") #: Regexp
    TAG_PATTERN = /<[a-zA-Z_][a-zA-Z0-9_]*(?:(?:\.|->)[a-zA-Z_][a-zA-Z0-9_]*)*>/.freeze #: Regexp
    CHARACTER_PATTERN = /'(?:[^'\\\n]|\\(?:['"?\\abfnrtv]|[0-7]{1,3}|x[0-9a-fA-F]+|u[0-9a-fA-F]{4}|U[0-9a-fA-F]{8}))'/.freeze #: Regexp
    STRING_PATTERN = /"(?:\\.|[^"\\\n])*"/.freeze #: Regexp

    # Whitespace and comments between an identifier and what follows it.
    TRIVIA = '(?>(?:\s+|/\*[\s\S]*?\*/|//.*(?:\n|$))*)' #: String
    # What follows an identifier which is the left-hand side of a rule: `id:` or `id[alias]:`.
    IDENT_COLON_PATTERN = /#{TRIVIA}(?:\[#{TRIVIA}(?>#{IDENTIFIER_PATTERN.source})#{TRIVIA}\])?#{TRIVIA}:/.freeze #: Regexp

    # The following patterns match a run of C code at once: ordinary text, comments
    # and literals. They stop where lex_c_code_slow needs to decide
    # something: braces in an action, the end symbol of the code, or the
    # beginning of a comment or a literal which is not terminated.
    # Every alternative is the same as what lex_c_code_slow consumes there.
    C_COMMENTS_AND_RAW_STRING = /\/\*.*?\*\/|\/\/(?:\\\r?\n|[^\n])*+|\/(?![\/*])|R"([^\s()\\]{0,16})\(.*?\)\1"|R/.source #: String
    C_STRING = /"(?:\\(?:\r\n|.)|[^"\\\r\n])*+"/.source #: String
    C_CHARACTER = /'(?:\\.|[^'\\])*+'|'/.source #: String
    # In an action: up to a brace. A double quote must begin a string literal.
    C_ACTION_CHUNK = /(?:[^{}"'\/R]++|#{C_COMMENTS_AND_RAW_STRING}|#{C_STRING}|#{C_CHARACTER})*+/m.freeze #: Regexp
    # In a prologue: up to "%}". Braces and unterminated strings are ordinary text.
    C_PROLOGUE_CHUNK = /(?:[^"'\/R%]++|#{C_COMMENTS_AND_RAW_STRING}|#{C_STRING}|"|#{C_CHARACTER}|%(?!\}))*+/m.freeze #: Regexp
    # In an epilogue: up to the end of the input, or the newline at the end
    # of the input unless it is a part of a comment.
    C_EPILOGUE_CHUNK = /(?:[^"'\/R\n]++|\n(?!\z)|#{C_COMMENTS_AND_RAW_STRING}|#{C_STRING}|"|#{C_CHARACTER})*+/m.freeze #: Regexp

    # Kinds of tokens by the first byte.
    TOKEN_KINDS = Array.new(256, 0) #: Array[Integer]
    "{}[](),:|;".each_byte { |byte| TOKEN_KINDS[byte] = 1 }
    TOKEN_KINDS["%".ord] = 2
    "?+*".each_byte { |byte| TOKEN_KINDS[byte] = 3 }
    TOKEN_KINDS["<".ord] = 4
    TOKEN_KINDS["'".ord] = 5
    TOKEN_KINDS['"'.ord] = 6
    "0123456789".each_byte { |byte| TOKEN_KINDS[byte] = 7 }
    (("a".."z").to_a + ("A".."Z").to_a + ["_", "."]).each { |char| TOKEN_KINDS[char.ord] = 8 }
    TOKEN_KINDS.freeze
    SINGLE_CHARACTER_TOKENS = Array.new(256) { |byte| byte < 128 ? byte.chr.freeze : nil }.freeze #: Array[String?]

    # @rbs (GrammarFile grammar_file) -> void
    def initialize(grammar_file)
      @grammar_file = grammar_file
      @scanner = StringScanner.new(grammar_file.text)
      @head_column = @head = @scanner.pos
      @head_line = @line = 1
      @status = :initial
      @end_symbol = nil
      # A column is a character offset. It is the same as a byte offset for ASCII text.
      @single_byte = grammar_file.text.ascii_only?
    end

    # @rbs () -> token?
    def next_token
      case @status
      when :initial
        lex_token
      when :c_declaration
        lex_c_code
      end
    end

    # @rbs () -> Integer
    def column
      if @single_byte
        @scanner.pos - @head
      else
        @scanner.string.byteslice(@head...@scanner.pos).length
      end
    end

    # @rbs () -> Location
    def location
      Location.at(@grammar_file, @head_line, @head_column, @line, column)
    end

    # @rbs () -> lexer_token?
    def lex_token
      scanner = @scanner
      string = scanner.string

      # Skip whitespace and comments.
      while true
        start = scanner.pos
        if (length = scanner.skip(/\s+/))
          # A single space or tab is the most common separator.
          unless length == 1 && string.getbyte(start) != 10
            blank = string.byteslice(start, length)
            count = blank.count("\n")
            if count > 0
              @line += count
              @head = start + blank.rindex("\n") + 1
            end
          end
        end

        break unless string.getbyte(scanner.pos) == 47 # "/"

        if scanner.skip(/\/\*/)
          start = scanner.pos
          length = scanner.skip(/[\s\S]*?\*\//)
          raise ParseError, location.generate_error_message("Unterminated comment") unless length

          count = string.byteslice(start, length).count("\n")
          if count > 0
            @line += count
            @head = scanner.pos
          end
        elsif scanner.skip(/\/\/.*/)
          newline if scanner.skip(/\n/)
        else
          break
        end
      end

      reset_first_position

      byte = string.getbyte(scanner.pos)
      return unless byte

      case TOKEN_KINDS[byte]
      when 1
        scanner.pos += 1
        s_value = SINGLE_CHARACTER_TOKENS[byte] #: String
        return [s_value, Lrama::Lexer::Token::Token.new(s_value: s_value, location: location)]
      when 2
        if (s_value = scanner.scan(SYMBOL_PATTERN) || scanner.scan(PERCENT_TOKEN_PATTERN))
          return [s_value, Lrama::Lexer::Token::Token.new(s_value: s_value, location: location)]
        end
      when 3
        scanner.pos += 1
        s_value = SINGLE_CHARACTER_TOKENS[byte] #: String
        return [s_value, Lrama::Lexer::Token::Token.new(s_value: s_value, location: location)]
      when 4
        if (s_value = scanner.scan(TAG_PATTERN))
          return [:TAG, Lrama::Lexer::Token::Tag.new(s_value: s_value, location: location)]
        end
      when 5
        if (s_value = scanner.scan(CHARACTER_PATTERN))
          return [:CHARACTER, Lrama::Lexer::Token::Char.new(s_value: s_value, location: location)]
        end
      when 6
        if (s_value = scanner.scan(STRING_PATTERN))
          return [:STRING, Lrama::Lexer::Token::Str.new(s_value: s_value, location: location)]
        end
      when 7
        s_value = scanner.scan(/\d+/) #: String
        return [:INTEGER, Lrama::Lexer::Token::Int.new(s_value: Integer(s_value), location: location)]
      when 8
        s_value = scanner.scan(IDENTIFIER_PATTERN) #: String
        token = Lrama::Lexer::Token::Ident.new(s_value: s_value, location: location)
        type =
          if scanner.match?(IDENT_COLON_PATTERN)
            :IDENT_COLON
          else
            :IDENTIFIER
          end
        return [type, token]
      end

      raise ParseError, location.generate_error_message("Unexpected token")
    end

    # @rbs () -> c_token
    def lex_c_code
      end_symbol = @end_symbol
      raise "end_symbol is not set" unless end_symbol

      reset_first_position
      scanner = @scanner
      start = scanner.pos

      # Scan runs of C code at once. Leave anything unusual to lex_c_code_slow.
      case end_symbol
      when '}'
        string = scanner.string
        nested = 0
        while true
          scanner.skip(C_ACTION_CHUNK)
          case string.getbyte(scanner.pos)
          when 123 # "{"
            nested += 1
            scanner.pos += 1
          when 125 # "}"
            break if nested == 0
            nested -= 1
            scanner.pos += 1
          else
            scanner.pos = start
            return lex_c_code_slow
          end
        end
      when '%}'
        scanner.skip(C_PROLOGUE_CHUNK)
        unless scanner.match?(/%\}/)
          scanner.pos = start
          return lex_c_code_slow
        end
      when '\Z'
        unless skip_plain_epilogue(start)
          scanner.skip(C_EPILOGUE_CHUNK)
          # "\Z" also matches before the newline at the end of the input.
          unless scanner.eos? || scanner.match?(/\n\z/)
            scanner.pos = start
            return lex_c_code_slow
          end
        end
      else
        return lex_c_code_slow
      end

      code = scanner.string.byteslice(start, scanner.pos - start) #: String
      count = code.count("\n")
      if count > 0
        @line += count
        @head = start + (code.b.rindex("\n") || 0) + 1
      end
      [:C_DECLARATION, Lrama::Lexer::Token::UserCode.new(s_value: code, location: location)]
    end

    # Scans C code piece by piece. This is the definition of what C code is,
    # and reports errors.
    #
    # @rbs () -> c_token
    def lex_c_code_slow
      nested = 0
      code = +''
      end_symbol = @end_symbol
      raise "end_symbol is not set" unless end_symbol

      end_symbol_pattern = Regexp.new(end_symbol)
      reset_first_position

      until @scanner.eos? do
        case
        when @scanner.scan(/{/)
          code << @scanner.matched
          nested += 1
        when @scanner.scan(/}/)
          if nested == 0 && end_symbol == '}'
            @scanner.unscan
            return [:C_DECLARATION, Lrama::Lexer::Token::UserCode.new(s_value: code, location: location)]
          else
            code << @scanner.matched
            nested -= 1
          end
        when @scanner.check(end_symbol_pattern)
          return [:C_DECLARATION, Lrama::Lexer::Token::UserCode.new(s_value: code, location: location)]
        when @scanner.scan(/\n/)
          code << @scanner.matched
          newline
        when (fragment = @scanner.scan(%r{
            /\* | //(?:\\\r?\n|[^\n])*
          | R"([^\s()\\]{0,16})\(.*?\)\1"
          | "(?:\\(?:\r\n|.)|[^"\\\r\n])*"
          | '(?:\\.|[^'\\])*'
        }mx))
          if fragment == '/*'
            comment = @scanner.scan_until(%r{\*/})
            raise ParseError, location.generate_error_message("Unterminated comment") unless comment

            fragment << comment
          end
          code << fragment
          @line += fragment.count("\n")
          if (last_newline = fragment.b.rindex("\n"))
            @head = @scanner.pos - fragment.bytesize + last_newline + 1
          end
        when end_symbol == '}' && @scanner.check(/"/)
          reset_first_position
          raise ParseError, location.generate_error_message("Unterminated string literal")
        else
          start = @scanner.pos
          # Search for delimiters without retaining backtracking positions for ordinary C text.
          if (length = @scanner.skip_until(%r{["'{}\n]|R"|/[/*]|%\}}))
            delimiter_size = @scanner.matched_size
            @scanner.pos -= delimiter_size
            if length > delimiter_size
              code << @scanner.string.byteslice(start, length - delimiter_size)
            else
              code << @scanner.getch
            end
          else
            code << @scanner.rest
            @scanner.terminate
          end
        end
      end

      if end_symbol == '\Z'
        return [:C_DECLARATION, Lrama::Lexer::Token::UserCode.new(s_value: code, location: location)]
      end

      raise ParseError, location.generate_error_message("Unexpected code: #{code}")
    end

    private

    # Moves to the end of an epilogue without reading it, and returns true, if
    # that is where lex_c_code_slow stops for sure.
    #
    # An epilogue is everything up to the end of the input. lex_c_code_slow
    # reads comments and literals in it only for the following two reasons.
    #
    # * A comment which is not terminated is an error. There is no such
    #   comment when "*/" follows the last "/*" of the epilogue, wherever they are.
    # * The newline at the end of the input is not a part of the epilogue,
    #   unless it is in a comment or a literal. Only a line comment which is
    #   continued by a backslash can end with a newline.
    #
    # @rbs (Integer start) -> bool
    def skip_plain_epilogue(start)
      string = @scanner.string
      size = string.bytesize
      epilogue = string.byteslice(start, size - start) #: String

      if (comment = epilogue.rindex("/*"))
        terminator = epilogue.rindex("*/")
        return false unless terminator && terminator >= comment + 2
      end

      if epilogue.end_with?("\n")
        return false if epilogue.end_with?("\\\n", "\\\r\n")
        @scanner.pos = size - 1
      else
        @scanner.pos = size
      end
      true
    end

    # @rbs () -> void
    def reset_first_position
      @head_line = line
      @head_column = column
    end

    # @rbs () -> void
    def newline
      @line += 1
      @head = @scanner.pos
    end
  end
end
