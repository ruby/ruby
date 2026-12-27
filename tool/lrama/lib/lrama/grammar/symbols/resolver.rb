# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Grammar
    class Symbols
      class Resolver
        # @rbs!
        #
        #   @symbols: Array[Grammar::Symbol]?
        #   @number: Integer
        #   @used_numbers: Hash[Integer, bool]
        #   @nterm_locations: Hash[Grammar::Symbol, Lexer::Location]
        #   @symbol_index: symbol_index?
        #   @symbols_sorted: bool
        #
        #   type symbol_index_entry = [Integer, Grammar::Symbol]
        #   type symbol_index = [Hash[::Symbol, Hash[String | Integer, symbol_index_entry]], Hash[String, symbol_index_entry]]

        attr_reader :terms #: Array[Grammar::Symbol]
        attr_reader :nterms #: Array[Grammar::Symbol]

        # @rbs () -> void
        def initialize
          @terms = []
          @nterms = []
          # A symbol's definition site is separate from its identity.
          @nterm_locations = {}
        end

        # @rbs () -> Array[Grammar::Symbol]
        def symbols
          @symbols ||= (@terms + @nterms)
        end

        # @rbs () -> Array[Grammar::Symbol]
        def sort_by_number!
          @symbol_index = nil
          @symbols_sorted = true
          symbols.sort_by!(&:number)
        end

        # @rbs (id: Grammar::Symbol::Id, ?alias_name: String?, ?tag: Lexer::Token::Tag?, ?token_id: Integer?, ?replace: bool, ?location: Lexer::Location?) -> Grammar::Symbol
        def add_term(id:, alias_name: nil, tag: nil, token_id: nil, replace: false, location: nil)
          sym = find_symbol_by_id(id)
          if alias_name&.start_with?('"') && (!sym || !sym.alias_name) && (literal = find_term_by_s_value(alias_name))
            if sym || (token_id && find_symbol_by_token_id(token_id))
              @terms.delete(literal)
              reset_symbols
            else
              sym = literal
              sym.id = id
              @symbol_index = nil
            end
          end

          if token_id && token_id != 0 && (sym.nil? || sym.token_id.nil?) && find_symbol_by_token_id(token_id)
            message = "code #{token_id} reassigned to token #{id.name}"
            raise(location&.generate_error_message(message) || message)
          end

          if sym
            if tag && (previous_tag = sym.tag)
              previous = previous_tag.location
              if previous && location
                previous, location = [previous, location].sort_by { |loc| [loc.first_line, loc.first_column] }
              end
              message = "%type redeclaration for #{id.name}"
              message = location&.generate_error_message(message) || message
              message += "\n" + previous.generate_error_message("previous declaration") if previous
              raise message
            end

            if token_id && sym.token_id && sym.token_id != token_id
              message = "redefining code of token #{id.name}"
              raise(location&.generate_error_message(message) || message)
            end

            if alias_name && sym.alias_name && sym.alias_name != alias_name
              add_term(id: Grammar::Symbol::Id.new(name: alias_name, kind: :string), location: location)
            end
            if alias_name && !sym.alias_name
              sym.alias_name = alias_name
              @symbol_index = nil
            end
            sym.tag ||= tag
            sym.token_id = token_id if token_id
            return sym
          end

          if token_id && (sym = find_symbol_by_token_id(token_id))
            if replace
              @symbol_index = nil
              sym.id = id
              sym.alias_name = alias_name
              sym.tag = tag
            end

            return sym
          end

          reset_symbols(keep_index: true)
          term = Symbol.new(
            id: id, alias_name: alias_name, number: nil, tag: tag,
            term: true, token_id: token_id, nullable: false
          )
          @terms << term
          if (index = @symbol_index)
            index_symbol(index, term, @terms.size - 1)
          end
          term
        end

        # @rbs (id: Grammar::Symbol::Id, ?alias_name: String?, ?tag: Lexer::Token::Tag?, ?location: Lexer::Location?) -> Grammar::Symbol
        def add_nterm(id:, alias_name: nil, tag: nil, location: nil)
          if (sym = find_symbol_by_id(id))
            @nterm_locations[sym] ||= location if location
            return sym
          end

          reset_symbols(keep_index: true)
          nterm = Symbol.new(
            id: id, alias_name: alias_name, number: nil, tag: tag,
            term: false, token_id: nil, nullable: nil,
          )
          @nterms << nterm
          if (index = @symbol_index)
            index_symbol(index, nterm, NTERM_RANK_OFFSET + @nterms.size - 1)
          end
          @nterm_locations[nterm] = location if location
          nterm
        end

        # @rbs (Grammar::Symbol symbol) -> Lexer::Location?
        def nterm_location(symbol)
          @nterm_locations[symbol]
        end

        # @rbs (::String s_value) -> Grammar::Symbol?
        def find_term_by_s_value(s_value)
          terms.find { |s| s.name == s_value }
        end

        # @rbs (::String s_value) -> Grammar::Symbol?
        def find_symbol_by_s_value(s_value)
          symbols.find { |s| s.name == s_value }
        end

        # @rbs (::String s_value) -> Grammar::Symbol
        def find_symbol_by_s_value!(s_value)
          find_symbol_by_s_value(s_value) || (raise "Symbol not found. value: `#{s_value}`")
        end

        # @rbs (Grammar::Symbol::Id id) -> Grammar::Symbol?
        def find_symbol_by_id(id)
          by_id, by_alias = symbol_index
          a = by_id[id.kind]&.[](symbol_key(id))
          b = by_alias[id.name]
          return b&.last unless a
          return a.last unless b
          a.first <= b.first ? a.last : b.last
        end

        NTERM_RANK_OFFSET = 1 << 40 #: Integer

        # @rbs (Grammar::Symbol::Id id, ?location: Lexer::Location?) -> Grammar::Symbol
        def find_symbol_by_id!(id, location: nil)
          symbol = find_symbol_by_id(id)
          return symbol if symbol

          message = "symbol #{id.name} is used, but is not defined as a token and has no rules"
          raise(location&.generate_error_message(message) || message)
        end

        # @rbs (Integer token_id) -> Grammar::Symbol?
        def find_symbol_by_token_id(token_id)
          symbols.find {|s| s.token_id == token_id }
        end

        # @rbs (Integer number) -> Grammar::Symbol
        def find_symbol_by_number!(number)
          sym = symbols[number]

          raise "Symbol not found. number: `#{number}`" unless sym
          raise "[BUG] Symbol number mismatch. #{number}, #{sym}" if sym.number != number

          sym
        end

        # @rbs (?api_token_raw: bool) -> void
        def fill_symbol_number(api_token_raw: false)
          # YYEMPTY = -2
          # YYEOF   =  0
          # YYerror =  1
          # YYUNDEF =  2
          @number = 3
          fill_terms_number(api_token_raw)
          fill_nterms_number
        end

        # @rbs (Array[Grammar::Type] types) -> void
        def fill_nterm_type(types)
          return if types.empty?

          # The first nterm of each ID, like find_nterm_by_id!.
          index = {} #: Hash[::Symbol, Hash[String, Grammar::Symbol]]
          @nterms.each do |nterm|
            id = nterm.id
            names = (index[id.kind] ||= {})
            names[id.name] ||= nterm
          end
          types.each do |type|
            id = type.id
            nterm = index[id.kind]&.[](id.name) || find_nterm_by_id!(id)
            nterm.tag = type.tag
          end
        end

        # @rbs (Array[Grammar::Printer] printers) -> void
        def fill_printer(printers)
          symbols.each do |sym|
            printers.each do |printer|
              printer.ident_or_tags.each do |ident_or_tag|
                case ident_or_tag
                when Lrama::Lexer::Token::Ident
                  sym.printer = printer if sym.id.ident? && sym.name == ident_or_tag.s_value
                when Lrama::Lexer::Token::Tag
                  sym.printer = printer if sym.tag == ident_or_tag
                else
                  raise "Unknown token type. #{printer}"
                end
              end
            end
          end
        end

        # @rbs (Array[Destructor] destructors) -> (Array[Grammar::Symbol] | bot)
        def fill_destructor(destructors)
          symbols.each do |sym|
            symbol_destructor = nil
            destructors.each do |destructor|
              destructor.ident_or_tags.each do |ident_or_tag|
                case ident_or_tag
                when Lrama::Lexer::Token::Ident
                  symbol_destructor = destructor if sym.id.ident? && sym.name == ident_or_tag.s_value
                when Lrama::Lexer::Token::Tag
                  sym.destructor = destructor if sym.tag == ident_or_tag
                else
                  raise "Unknown token type. #{destructor}"
                end
              end
            end
            sym.destructor = symbol_destructor if symbol_destructor
          end
        end

        # @rbs (Array[Grammar::ErrorToken] error_tokens) -> void
        def fill_error_token(error_tokens)
          symbols.each do |sym|
            error_tokens.each do |token|
              token.ident_or_tags.each do |ident_or_tag|
                case ident_or_tag
                when Lrama::Lexer::Token::Ident
                  sym.error_token = token if sym.id.ident? && sym.name == ident_or_tag.s_value
                when Lrama::Lexer::Token::Tag
                  sym.error_token = token if sym.tag == ident_or_tag
                else
                  raise "Unknown token type. #{token}"
                end
              end
            end
          end
        end

        # @rbs () -> void
        def validate!
          validate_number_uniqueness!
          validate_alias_name_uniqueness!
        end

        private

        # @rbs (Grammar::Symbol::Id id) -> Grammar::Symbol
        def find_nterm_by_id!(id)
          @nterms.find do |s|
            s.id == id
          end || (raise "Symbol not found. #{id}")
        end

        # @rbs (bool api_token_raw) -> void
        def fill_terms_number(api_token_raw)
          # Like Bison, allocate above explicit token codes and the character range.
          token_ids = @terms.map(&:token_id).compact
          token_id = [256, token_ids.max || 0].max + 1

          named_token_ids = {} #: Hash[Integer, bool]
          @terms.each do |sym|
            named_token_ids[sym.token_id] = true if sym.token_id && !sym.character?
          end

          @terms.each do |sym|
            while used_numbers[@number] do
              @number += 1
            end

            if sym.number.nil?
              sym.number = @number
              used_numbers[@number] = true
              @number += 1
            end

            if api_token_raw
              if sym.character?
                raise "character literal #{sym.name} cannot be used with %define api.token.raw"
              end

              sym.token_id = sym.number
            elsif sym.character?
              code = Lexer::Token::Char.codepoint(sym.name)

              raise "Unknown Char s_value #{sym}" unless code

              unless (1..255).cover?(code)
                raise "Invalid character: `#{sym.name}`. Character code must be between 1 and 255."
              end

              if sym.token_id.nil? && named_token_ids[code]
                raise "code #{code} reassigned to token #{sym.name}"
              end

              sym.token_id ||= code
            elsif sym.token_id.nil?
              if sym.error_symbol? && !token_ids.include?(256)
                sym.token_id = 256
              else
                sym.token_id = token_id
                token_id += 1
              end
            end
          end
        end

        # @rbs () -> void
        def fill_nterms_number
          token_id = 0

          @nterms.each do |sym|
            while used_numbers[@number] do
              @number += 1
            end

            if sym.number.nil?
              sym.number = @number
              used_numbers[@number] = true
              @number += 1
            end

            if sym.token_id.nil?
              sym.token_id = token_id
              token_id += 1
            end
          end
        end

        # @rbs () -> Hash[Integer, bool]
        def used_numbers
          return @used_numbers if defined?(@used_numbers)

          @used_numbers = {}
          symbols.map(&:number).each do |n|
            @used_numbers[n] = true
          end
          @used_numbers
        end

        # @rbs () -> void
        def validate_number_uniqueness!
          invalid = symbols.group_by(&:number).select do |number, syms|
            syms.count > 1
          end

          return if invalid.empty?

          raise "Symbol number is duplicated. #{invalid}"
        end

        # @rbs () -> void
        def validate_alias_name_uniqueness!
          invalid = symbols.select(&:alias_name).group_by(&:alias_name).select do |alias_name, syms|
            syms.count > 1
          end

          return if invalid.empty?

          raise "Symbol alias name is duplicated. #{invalid}"
        end

        # @rbs (?keep_index: bool) -> void
        def reset_symbols(keep_index: false)
          @symbols = nil
          @symbol_index = nil if !keep_index || @symbols_sorted
          @symbols_sorted = false
        end

        # Index that reproduces the "first match in `symbols` order" semantics of
        # the former linear search. Rank is position in `symbols`; while `symbols`
        # is `@terms + @nterms`, nterms are ranked after all terms so appends never
        # shift existing ranks.
        #
        # @rbs () -> symbol_index
        def symbol_index
          if (cached = @symbol_index)
            return cached
          end

          index = [{}, {}] #: symbol_index
          if @symbols_sorted
            symbols.each_with_index { |s, i| index_symbol(index, s, i) }
          else
            @terms.each_with_index { |s, i| index_symbol(index, s, i) }
            @nterms.each_with_index { |s, i| index_symbol(index, s, NTERM_RANK_OFFSET + i) }
          end
          @symbol_index = index
        end

        # @rbs (Grammar::Symbol::Id id) -> (String | Integer)
        def symbol_key(id)
          return id.name unless id.char?

          Lexer::Token::Char.codepoint(id.name) || id.name
        end

        # @rbs (symbol_index index, Grammar::Symbol sym, Integer rank) -> void
        def index_symbol(index, sym, rank)
          by_id, by_alias = index
          names = (by_id[sym.id.kind] ||= {})
          key = symbol_key(sym.id)
          cur = names[key]
          names[key] = [rank, sym] if cur.nil? || cur.first > rank
          if (al = sym.alias_name)
            cur = by_alias[al]
            by_alias[al] = [rank, sym] if cur.nil? || cur.first > rank
          end
        end
      end
    end
  end
end
