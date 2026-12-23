# rbs_inline: enabled
# frozen_string_literal: true

require_relative "code/destructor_code"
require_relative "code/initial_action_code"
require_relative "code/no_reference_code"
require_relative "code/printer_code"
require_relative "code/rule_action"

module Lrama
  class Grammar
    class Code
      # The following methods are delegated to the token.

      # @rbs () -> String
      def s_value
        token_code.s_value
      end

      # @rbs () -> Integer
      def line
        token_code.line
      end

      # @rbs () -> Integer
      def column
        token_code.column
      end

      # @rbs () -> Array[Lrama::Grammar::Reference]
      def references
        token_code.references
      end

      attr_reader :type #: ::Symbol
      attr_reader :token_code #: Lexer::Token::UserCode

      # @rbs (type: ::Symbol, token_code: Lexer::Token::UserCode) -> void
      def initialize(type:, token_code:)
        @type = type
        @token_code = token_code
      end

      # @rbs (Code other) -> bool
      def ==(other)
        self.class == other.class &&
        self.type == other.type &&
        self.token_code == other.token_code
      end

      # $$, $n, @$, @n are translated to C code
      #
      # @rbs () -> String
      def translated_code
        token_code.replace_references { |ref| reference_to_c(ref) }
      end

      private

      # @rbs (Lrama::Grammar::Reference ref) -> bot
      def reference_to_c(ref)
        raise NotImplementedError.new("#reference_to_c is not implemented")
      end
    end
  end
end
