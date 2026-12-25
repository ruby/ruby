# rbs_inline: enabled
# frozen_string_literal: true

# Symbol is both of nterm and term
# `number` is both for nterm and term
# `token_id` is tokentype for term, internal sequence number for nterm
#

module Lrama
  class Grammar
    class Symbol
      class Id
        attr_reader :name #: String
        attr_reader :kind #: :ident | :char | :string

        # @rbs (name: String, kind: :ident | :char | :string) -> void
        def initialize(name:, kind:)
          @name = name
          @kind = kind
        end

        # @rbs (Lexer::Token::Base token) -> Id
        def self.from_token(token)
          # @type var kind: :ident | :char | :string
          kind =
            case token
            when Lexer::Token::Ident
              :ident
            when Lexer::Token::Char
              :char
            when Lexer::Token::Str
              :string
            else
              raise "Unexpected symbol token: #{token.class}"
            end

          new(name: token.s_value, kind: kind)
        end

        # @rbs (Id other) -> bool
        def ==(other)
          self.class == other.class && kind == other.kind && name == other.name
        end

        # @rbs () -> bool
        def char?
          kind == :char
        end

        # @rbs () -> bool
        def ident?
          kind == :ident
        end
      end

      attr_accessor :id #: Id
      attr_accessor :alias_name #: String?
      attr_reader :number #: Integer
      attr_accessor :number_bitmap #: Bitmap::bitmap
      attr_accessor :tag #: Lexer::Token::Tag?
      attr_accessor :token_id #: Integer
      attr_accessor :nullable #: bool
      attr_accessor :precedence #: Precedence?
      attr_accessor :printer #: Printer?
      attr_accessor :destructor #: Destructor?
      attr_accessor :error_token #: ErrorToken
      attr_writer :first_set #: Set[Grammar::Symbol]
      attr_writer :first_set_bitmap #: Bitmap::bitmap
      # Grammar which computes first sets when they are referred.
      attr_writer :first_set_source #: Grammar?
      attr_reader :term #: bool
      attr_writer :eof_symbol #: bool
      attr_writer :error_symbol #: bool
      attr_writer :undef_symbol #: bool
      attr_writer :accept_symbol #: bool
      attr_writer :midrule #: bool

      # @rbs (id: Id, term: bool, ?alias_name: String?, ?number: Integer?, ?tag: Lexer::Token::Tag?,
      #      ?token_id: Integer?, ?nullable: bool?, ?precedence: Precedence?, ?printer: Printer?) -> void
      def initialize(id:, term:, alias_name: nil, number: nil, tag: nil, token_id: nil, nullable: nil, precedence: nil, printer: nil, destructor: nil)
        @id = id
        @alias_name = alias_name
        @number = number
        @tag = tag
        @term = term
        @token_id = token_id
        @nullable = nullable
        @precedence = precedence
        @printer = printer
        @destructor = destructor
      end

      # @rbs () -> Set[Grammar::Symbol]
      def first_set
        @first_set_source&.resolve_first_sets
        @first_set
      end

      # @rbs () -> Bitmap::bitmap
      def first_set_bitmap
        @first_set_source&.resolve_first_sets
        @first_set_bitmap
      end

      # @rbs (Integer) -> void
      def number=(number)
        @number = number
        @number_bitmap = Bitmap::from_integer(number)
      end

      # @rbs () -> bool
      def term?
        term
      end

      # @rbs () -> bool
      def nterm?
        !term
      end

      # @rbs () -> bool
      def character?
        term? && id.char?
      end

      # @rbs () -> bool
      def eof_symbol?
        !!@eof_symbol
      end

      # @rbs () -> bool
      def error_symbol?
        !!@error_symbol
      end

      # @rbs () -> bool
      def undef_symbol?
        !!@undef_symbol
      end

      # @rbs () -> bool
      def accept_symbol?
        !!@accept_symbol
      end

      # @rbs () -> bool
      def midrule?
        !!@midrule
      end

      # @rbs () -> String
      def name
        id.name
      end

      # @rbs () -> String
      def display_name
        alias_name || name
      end

      # @rbs () -> bool
      def c_identifier?
        name.match?(/\A[a-zA-Z_][a-zA-Z_0-9]*\z/)
      end

      # name for yysymbol_kind_t
      #
      # See: b4_symbol_kind_base
      # @type var name: String
      # @rbs () -> String
      def enum_name
        case
        when accept_symbol?
          res = "YYACCEPT"
        when eof_symbol?
          res = "YYEOF"
        when c_identifier?
          res = name
        else
          res = "#{number}-#{display_name}"
        end

        "YYSYMBOL_" + res.gsub(/\W+/, "_")
      end

      # comment for yysymbol_kind_t
      #
      # @rbs () -> String?
      def comment
        case
        when accept_symbol?
          # YYSYMBOL_YYACCEPT
          name
        when eof_symbol?
          # YYEOF
          alias_name
        when (term? && 0 < token_id && token_id < 128)
          # YYSYMBOL_3_backslash_, YYSYMBOL_14_
          display_name
        when midrule?
          # YYSYMBOL_21_1
          name
        else
          # YYSYMBOL_keyword_class, YYSYMBOL_strings_1
          display_name
        end
      end
    end
  end
end
