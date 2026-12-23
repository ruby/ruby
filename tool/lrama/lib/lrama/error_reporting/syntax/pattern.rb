# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Syntax
      Pattern = Struct.new(
        :expr,      #: Parser::expression
        :lookahead, #: Array[[:token | :first, String]]
        :line       #: Integer
      )
    end
  end
end
