# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    module Event
      Reduce = Struct.new(
        :rule,          #: Grammar::Rule
        :popped_states, #: Array[Integer]
        :goto_state,    #: Integer
        :from_state     #: Integer
      )
    end
  end
end
