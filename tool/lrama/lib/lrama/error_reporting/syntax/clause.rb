# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Syntax
      Clause = Struct.new(
        :patterns,    #: Array[Pattern]
        :action,      #: String
        :partial,     #: bool
        :line,        #: Integer
        :action_line, #: Integer
        :number       #: Integer
      )
    end
  end
end
