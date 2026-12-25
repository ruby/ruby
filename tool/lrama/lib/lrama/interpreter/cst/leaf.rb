# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    class CST
      Leaf = Struct.new(
        :symbol,  #: Grammar::Symbol
        :position #: Integer
      )
    end
  end
end
