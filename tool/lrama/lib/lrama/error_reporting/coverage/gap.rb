# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Coverage
      Gap = Struct.new(
        :rule,        #: String?
        :state,       #: Integer
        :stack,       #: Array[Integer]
        :lookahead,   #: String
        :sentence,    #: Array[String]
        :pattern,     #: String
        :conditional, #: bool
      )
    end
  end
end
