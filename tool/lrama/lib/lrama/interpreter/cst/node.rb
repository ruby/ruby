# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Interpreter
    class CST
      Node = Struct.new(
        :symbol,  #: Grammar::Symbol
        :rule,    #: Grammar::Rule
        :children #: Array[element]
      )
    end
  end
end
