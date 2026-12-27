# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Syntax
      class Lexer
        Token = Struct.new(
          :text,   #: String
          :line,   #: Integer
          :column  #: Integer
        )
      end
    end
  end
end
