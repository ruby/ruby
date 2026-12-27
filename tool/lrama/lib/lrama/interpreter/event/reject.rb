# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    module Event
      Reject = Struct.new(
        :position,  #: Integer
        :lookahead, #: Grammar::Symbol?
        :stack      #: Array[Integer]
      )
    end
  end
end
