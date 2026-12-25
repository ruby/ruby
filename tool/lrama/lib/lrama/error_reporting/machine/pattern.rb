# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Machine
      Pattern = Struct.new(
        :id,                  #: Integer
        :line,                #: Integer
        :lookahead,           #: Array[Integer]?
        :captures,            #: Hash[String, Integer]
        :capture_symbols,     #: Hash[String, Array[Integer]?]
        :guaranteed_captures, #: Array[String]
        :variants,            #: Array[Pattern]?
        :dfa                  #: Dfa
      )
    end
  end
end
