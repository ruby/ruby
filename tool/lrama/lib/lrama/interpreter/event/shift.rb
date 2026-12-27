# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    module Event
      Shift = Struct.new(
        :from_state, #: Integer
        :to_state,   #: Integer
        :token,      #: Grammar::Symbol
        :position    #: Integer
      )
    end
  end
end
