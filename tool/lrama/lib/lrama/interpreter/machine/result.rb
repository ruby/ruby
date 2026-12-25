# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    class Machine
      Result = Struct.new(
        :outcome,   #: :accept | :reject | :incomplete
        :position,  #: Integer?
        :lookahead, #: Grammar::Symbol?
        :stack,     #: Array[Integer]
        :expected   #: Array[Grammar::Symbol]
      )
    end
  end
end
