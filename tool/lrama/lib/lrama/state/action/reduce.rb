# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class State
    class Action
      class Reduce
        # TODO: rbs-inline 0.11.0 doesn't support instance variables.
        #       Move these type declarations above instance variable definitions, once it's supported.
        #       see: https://github.com/soutaro/rbs-inline/pull/149
        #
        # @rbs!
        #   interface _BitmapToTerms
        #     def terms_of_bitmap: (Bitmap::bitmap) -> Array[Grammar::Symbol]
        #   end
        #
        #   @item: Item
        #   @look_ahead: Array[Grammar::Symbol]?
        #   @look_ahead_bits: Bitmap::bitmap?
        #   @look_ahead_decoder: _BitmapToTerms?
        #   @look_ahead_sources: Hash[Grammar::Symbol, Array[Action::Goto]]?
        #   @not_selected_symbols: Array[Grammar::Symbol]?
        #   @not_selected_bits: Bitmap::bitmap

        attr_reader :item #: Item
        attr_reader :look_ahead_sources #: Hash[Grammar::Symbol, Array[Action::Goto]]?
        # Bitmap of the terms which are removed from the lookahead set by the conflict resolution.
        attr_reader :not_selected_bits #: Bitmap::bitmap

        # https://www.gnu.org/software/bison/manual/html_node/Default-Reductions.html
        attr_accessor :default_reduction #: bool

        # @rbs (Item item) -> void
        def initialize(item)
          @item = item
          @look_ahead = nil
          @look_ahead_bits = nil
          @look_ahead_sources = nil
          @not_selected_symbols = nil
          @not_selected_bits = 0
        end

        # @rbs () -> Grammar::Rule
        def rule
          @item.rule
        end

        # The lookahead set is kept as a bitmap of term numbers and converted
        # to symbols on demand.
        #
        # @rbs () -> Array[Grammar::Symbol]?
        def look_ahead
          bits = @look_ahead_bits
          @look_ahead ||= @look_ahead_decoder&.terms_of_bitmap(bits) if bits
          @look_ahead
        end

        # @rbs (Array[Grammar::Symbol] look_ahead) -> Array[Grammar::Symbol]
        def look_ahead=(look_ahead)
          @look_ahead_bits = nil
          @look_ahead_decoder = nil
          @look_ahead = look_ahead.freeze
        end

        # @rbs () -> Bitmap::bitmap?
        def look_ahead_bits
          @look_ahead_bits ||= begin
            look_ahead = @look_ahead
            if look_ahead
              bits = 0
              look_ahead.each { |sym| bits |= 1 << sym.number }
              bits
            end
          end
        end

        # @rbs (Bitmap::bitmap bits, _BitmapToTerms decoder) -> void
        def set_look_ahead_bits(bits, decoder)
          @look_ahead_bits = bits
          @look_ahead_decoder = decoder
          @look_ahead = nil
        end

        # @rbs (Hash[Grammar::Symbol, Array[Action::Goto]] sources) -> Hash[Grammar::Symbol, Array[Action::Goto]]
        def look_ahead_sources=(sources)
          @look_ahead_sources = sources.freeze
        end

        # @rbs () -> Array[Grammar::Symbol]
        def not_selected_symbols
          @not_selected_symbols ||= []
        end

        # @rbs (Grammar::Symbol sym) -> Array[Grammar::Symbol]
        def add_not_selected_symbol(sym)
          @not_selected_bits |= 1 << sym.number
          not_selected_symbols << sym
        end

        # @rbs () -> (::Array[Grammar::Symbol?])
        def selected_look_ahead
          if (look_ahead = self.look_ahead)
            not_selected = @not_selected_symbols
            not_selected ? look_ahead - not_selected : look_ahead
          else
            []
          end
        end

        # @rbs () -> Bitmap::bitmap
        def selected_look_ahead_bits
          bits = look_ahead_bits
          bits ? bits & ~@not_selected_bits : 0
        end

        # @rbs () -> void
        def clear_conflicts
          @not_selected_symbols = nil
          @not_selected_bits = 0
          @default_reduction = nil
        end
      end
    end
  end
end
